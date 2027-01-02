# Saints Reborn - builds saintsrow.exe from the ReXGlue SDK (v0.15), the code
# generated from your own copy of the game (dist/game/default.xex, see
# scripts/setup.ps1) and the sources in src/.
cmake_minimum_required(VERSION 3.25)
project(saintsrow LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(DEFINED ENV{REXSDK})
    list(PREPEND CMAKE_PREFIX_PATH $ENV{REXSDK})
endif()
find_package(rexglue 0.15.0 REQUIRED CONFIG)

# Setup on Linux builds the Windows game with a recompiler built for Linux.
set(SR_REXGLUE_TOOL "" CACHE FILEPATH "rexglue recompiler to run for codegen (cross builds)")
if(SR_REXGLUE_TOOL)
    set_target_properties(rex::rexglue PROPERTIES
        IMPORTED_LOCATION "${SR_REXGLUE_TOOL}" IMPORTED_LOCATION_RELEASE "${SR_REXGLUE_TOOL}")
endif()

# The build runs codegen (saintsrow_manifest.toml next to this file) into
# generated/default (git-ignored) whenever the manifest or the game
# executable changes.
rexglue_project(saintsrow OUTPUT_DIR generated/default)

# ---------------------------------------------------------------------------
# Whompay's Mod Loader dependencies (downloaded at configure time)
# ---------------------------------------------------------------------------
include(FetchContent)
# SOURCE_SUBDIR points at a folder without a CMakeLists.txt, so the sources
# are only downloaded; the libraries are defined below.
FetchContent_Declare(lua
    GIT_REPOSITORY https://github.com/lua/lua.git
    GIT_TAG v5.4.7
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR no-cmake)
# patches/minhook-trampoline.patch: MinHook decodes the instruction after the
# bytes it moves to the trampoline before it checks it has enough of them. Its
# decoder doesn't know AVX, so it refused hundreds of recompiled functions whose
# short prologue is followed by an AVX instruction (camera manager 82109608).
find_package(Git REQUIRED)
FetchContent_Declare(minhook
    GIT_REPOSITORY https://github.com/TsudaKageyu/minhook.git
    GIT_TAG v1.3.4
    GIT_SHALLOW TRUE
    PATCH_COMMAND ${CMAKE_COMMAND} -DGIT=${GIT_EXECUTABLE}
        -DPATCH=${CMAKE_CURRENT_SOURCE_DIR}/../patches/minhook-trampoline.patch
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/apply_patch.cmake
    SOURCE_SUBDIR no-cmake)
FetchContent_Declare(zlib
    GIT_REPOSITORY https://github.com/madler/zlib.git
    GIT_TAG v1.3.1
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR no-cmake)
FetchContent_MakeAvailable(lua minhook zlib)

add_library(wml_zlib STATIC
    ${zlib_SOURCE_DIR}/adler32.c ${zlib_SOURCE_DIR}/compress.c ${zlib_SOURCE_DIR}/crc32.c
    ${zlib_SOURCE_DIR}/deflate.c ${zlib_SOURCE_DIR}/inffast.c ${zlib_SOURCE_DIR}/inflate.c
    ${zlib_SOURCE_DIR}/inftrees.c ${zlib_SOURCE_DIR}/trees.c ${zlib_SOURCE_DIR}/uncompr.c
    ${zlib_SOURCE_DIR}/zutil.c)
target_include_directories(wml_zlib PUBLIC ${zlib_SOURCE_DIR})
target_compile_definitions(wml_zlib PRIVATE _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_DEPRECATE)

file(GLOB WML_LUA_SOURCES ${lua_SOURCE_DIR}/*.c)
list(FILTER WML_LUA_SOURCES EXCLUDE REGEX "/(lua|luac|onelua|ltests)\\.c$")
add_library(wml_lua STATIC ${WML_LUA_SOURCES} src/wml/lua_utf8_files.c)
target_include_directories(wml_lua PUBLIC ${lua_SOURCE_DIR})
target_compile_definitions(wml_lua PRIVATE _CRT_SECURE_NO_WARNINGS)
# Lua opens files by UTF-8 name (mods in a folder with non-ASCII characters).
target_compile_options(wml_lua PRIVATE "SHELL:-include \"${CMAKE_CURRENT_SOURCE_DIR}/src/wml/lua_utf8_files.h\"")

add_library(wml_minhook STATIC
    ${minhook_SOURCE_DIR}/src/buffer.c
    ${minhook_SOURCE_DIR}/src/hook.c
    ${minhook_SOURCE_DIR}/src/trampoline.c
    ${minhook_SOURCE_DIR}/src/hde/hde64.c)
target_include_directories(wml_minhook PUBLIC ${minhook_SOURCE_DIR}/include)

# ---------------------------------------------------------------------------
# Compile options shared by the recompiled code and the hand-written sources
# ---------------------------------------------------------------------------
set(SR_CODE_OPTIONS
    -fno-strict-aliasing
    # precise, not strict: strict turned every float operation of the recompiled
    # code into a constrained operation (no single-precision math, no
    # vectorizing, ~35-40% more float instructions). The results are the same
    # (IEEE, no reassociation; contract=off keeps separate multiply + add).
    -ffp-model=precise
    -ffp-contract=off
    # clang 22 notes that contract=off replaces precise's own contract mode.
    -Wno-overriding-option
    -fno-char8_t
)
# x86-64-v3 (Haswell / Zen and newer: AVX2, BMI2, LZCNT, MOVBE). MOVBE lets
# the big-endian guest loads/stores of the recompiled code be one
# instruction instead of load + byte swap.
# auto (default) = what the CPU doing the build supports: players build the
# game on their own PC (scripts/setup.ps1), so an old laptop gets v2.
set(SR_CPU_LEVEL "auto" CACHE STRING "Recompiled code CPU level: auto, v3, v2 or sse41")
option(SR_COMPAT_EXE "Name a v2 build saintsrow_compat.exe (the fallback exe next to a v3 build)" OFF)
set(SR_CPU_LEVEL_USED "${SR_CPU_LEVEL}")
if(SR_CPU_LEVEL STREQUAL "auto")
    try_run(SR_CPU_PROBE_RUN SR_CPU_PROBE_COMPILED
        ${CMAKE_BINARY_DIR}/cpu_level_probe
        ${CMAKE_CURRENT_SOURCE_DIR}/cmake/cpu_level_probe.c
        COMPILE_DEFINITIONS -mxsave
        RUN_OUTPUT_VARIABLE SR_CPU_PROBE_OUT)
    if(SR_CPU_PROBE_COMPILED AND SR_CPU_PROBE_OUT STREQUAL "v3")
        set(SR_CPU_LEVEL_USED "v3")
    else()
        # v2 also when the probe could not be built or run: that build
        # runs on every supported CPU, an AVX2 one would not.
        set(SR_CPU_LEVEL_USED "v2")
        if(NOT SR_CPU_PROBE_OUT STREQUAL "v2")
            message(WARNING "CPU level probe failed; building for x86-64-v2 (runs on every supported CPU)")
        endif()
    endif()
    message(STATUS "Recompiled code CPU level (auto): ${SR_CPU_LEVEL_USED}")
endif()
if(SR_CPU_LEVEL_USED STREQUAL "v3")
    list(APPEND SR_CODE_OPTIONS -march=x86-64-v3)
elseif(SR_CPU_LEVEL_USED STREQUAL "v2")
    # For older CPUs (SSE4.2 + POPCNT: Nehalem / Bulldozer and newer, i.e.
    # everything from ~2009 on).
    list(APPEND SR_CODE_OPTIONS -march=x86-64-v2)
endif()

# Profile-guided optimization of the recompiled code (clang PGO):
#   SR_PGO=gen -> instrumented exe, writes pgo_saintsrow.profraw next to where
#                 it runs (every 30 s and on close) - play a few minutes.
#   SR_PGO=use -> optimized with SR_PGO_PROFILE (llvm-profdata merge output).
# Separate build folders (build/game_pgo_gen, build/game_pgo_use) keep the
# normal build untouched. The profiles in pgo/ were recorded with this SDK
# and the clang in pgo/llvm_version.txt (setup uses them only with that one).
set(SR_PGO "off" CACHE STRING "Profile-guided optimization: off, gen or use")
set(SR_PGO_PROFILE "${CMAKE_CURRENT_SOURCE_DIR}/../pgo/saintsrow.profdata" CACHE FILEPATH "Merged PGO profile")
if(SR_PGO STREQUAL "gen")
    list(APPEND SR_CODE_OPTIONS -fprofile-generate)
elseif(SR_PGO STREQUAL "use")
    list(APPEND SR_CODE_OPTIONS "-fprofile-use=${SR_PGO_PROFILE}"
        -Wno-profile-instr-unprofiled -Wno-profile-instr-out-of-date -Wno-profile-instr-missing
        -Wno-backend-plugin)
endif()

# ---------------------------------------------------------------------------
# The hand-written host code: hooks, overlays, menus, mod loader
# ---------------------------------------------------------------------------
# An OBJECT library and never a STATIC one: an archive member is only linked
# for an undefined symbol, and the weak generated functions and the SDK's
# exports already define every symbol the hooks replace.
set(SAINTSROW_SOURCES
    src/midasm_hooks.cpp
    src/sr_settings.cpp
    src/sr_online.cpp
    src/exports.cpp
    src/stubs.cpp
    src/fps_overlay.cpp
    src/perf_monitor.cpp
    src/kbm.cpp
    src/options_menu.cpp
    src/music_player.cpp
    src/hw_profile.cpp
    src/shadow_probe.cpp
    src/coop_menu.cpp
    src/online_integrity.cpp
    src/online_players.cpp
    src/chat.cpp
    src/glyphs.cpp
    src/profiler.cpp
    src/render_fixes.cpp
    src/world_studio_bridge.cpp
    src/wml/mod_list.cpp
    src/wml/mod_loader.cpp
    src/wml/lua_mods.cpp
    src/wml/packfile.cpp
    src/wml/patch_phase.cpp
    src/wml/fair_play.cpp
    src/discord_presence.cpp
    src/gangs_bridge.cpp
    src/keyboard_ui.cpp
    src/friends_ui.cpp
    src/achievements_ui.cpp
    src/mp_timer_diag.cpp
    src/native_renderer_bridge.cpp
    src/photo_mode.cpp
    src/photo_panel.cpp
    src/user_data_migration.cpp
    # The online layer: Xbox Live and System Link over Epic Online Services.
    # Its Epic part is SaintsRebornOnline.dll (below), which the exe loads
    # when it is there (eos_lan_loader.cpp).
    src/online/online_core.cpp
    src/online/eos_lan_loader.cpp
    src/online/online_identity.cpp
    src/online/lan.cpp
    src/online/xam_msg_online.cpp
    src/online/xam_net_online.cpp
    src/online/xam_notify_online.cpp
    src/online/xam_user_online.cpp
    src/online/xgi_live.cpp
    src/online/xlivebase_live.cpp
)
# Epic Online Services SDK (SR_EOS = folder with SDK\ and eos.ini, kept out of
# the repository). With it the build also makes SaintsRebornOnline.dll and an
# Epic co-op DLL (the online pack, scripts/make_online_pack.ps1). Without it
# the exe is the same, and online play over Epic comes from the online pack
# (co-op by direct IP only until it is installed).
set(SR_EOS "" CACHE PATH "Epic Online Services folder (SDK\\ + eos.ini), optional")
if(SR_EOS AND EXISTS "${SR_EOS}/SDK/Include/eos_sdk.h")
    set(SR_EOS_FOUND ON)
else()
    set(SR_EOS_FOUND OFF)
endif()
# The port's own GPU front end (stubs.cpp): each command buffer goes to the
# GPU from the game's D3D layer instead of through the ring buffer, as on
# v0.10. It needs the command stream calls of the GPU patches to the SDK
# (patches/rexglue-sdk/20-gpu); OFF lets the SDK execute the game's ring buffer.
option(SR_GPU_DIRECT_SUBMIT "Hand command buffers to the GPU directly (needs the SDK's GPU patches)" ON)
if(SR_GPU_DIRECT_SUBMIT)
    message(STATUS "GPU command buffers: submitted directly (SR_GPU_DIRECT_SUBMIT)")
else()
    # A build folder configured before the option defaulted to ON keeps OFF in its cache.
    message(WARNING "SR_GPU_DIRECT_SUBMIT is OFF: the SDK executes the game's ring buffer, not the port's own "
        "GPU front end. If this build folder dates from before the option defaulted to ON, configure it once "
        "with -DSR_GPU_DIRECT_SUBMIT=ON.")
endif()
add_library(saintsrow_common OBJECT ${SAINTSROW_SOURCES})
rexglue_setup_host_library(saintsrow_common)
target_include_directories(saintsrow_common PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../modding/include)
target_link_libraries(saintsrow_common PRIVATE wml_lua wml_minhook wml_zlib)
target_compile_definitions(saintsrow_common PRIVATE _CRT_SECURE_NO_WARNINGS
    SR_GPU_DIRECT_SUBMIT=$<BOOL:${SR_GPU_DIRECT_SUBMIT}>)
target_link_libraries(saintsrow_common PRIVATE winmm winhttp ws2_32 bcrypt)
target_compile_options(saintsrow_common PRIVATE ${SR_CODE_OPTIONS} $<$<CONFIG:Release>:-O3>)

add_executable(saintsrow WIN32 src/main.cpp res/saintsreborn.rc)
# The generated code builds into the OBJECT library saintsrow_recompiled with
# the SDK's options and precompiled header; the project's own options follow
# them. rexglue_setup_target also copies the SDK libraries, modules and
# drivers next to the exe after each build.
# On a fresh tree the library exists from the configure step that follows
# the build's first codegen run.
rexglue_setup_target(saintsrow)
if(TARGET saintsrow_recompiled)
    target_compile_options(saintsrow_recompiled PRIVATE ${SR_CODE_OPTIONS})
    if(SR_CPU_LEVEL_USED STREQUAL "v2")
        # No FMA3: replace the runtime's slow software std::fma in the
        # recompiled code with an exact fast path (src/fast_fma.h).
        target_compile_options(saintsrow_recompiled PRIVATE
            "SHELL:-include \"${CMAKE_CURRENT_SOURCE_DIR}/src/fast_fma.h\"")
    endif()
endif()
target_include_directories(saintsrow PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../modding/include)
target_compile_definitions(saintsrow PRIVATE _CRT_SECURE_NO_WARNINGS
    SR_GPU_DIRECT_SUBMIT=$<BOOL:${SR_GPU_DIRECT_SUBMIT}>)
target_compile_options(saintsrow PRIVATE ${SR_CODE_OPTIONS})
target_link_libraries(saintsrow PRIVATE saintsrow_common winmm winhttp wml_lua wml_minhook wml_zlib)
if(SR_PGO STREQUAL "gen")
    target_link_options(saintsrow PRIVATE -fprofile-generate)
    target_compile_definitions(saintsrow PRIVATE SR_PGO_GEN=1)
endif()
if(SR_CPU_LEVEL_USED STREQUAL "v3")
    # The process starts in cpu_gate.cpp (plain x86-64): on a CPU without
    # the v3 features it runs saintsrow_compat.exe (SR_CPU_LEVEL=v2)
    # instead of crashing on the first AVX2/BMI/MOVBE instruction.
    target_sources(saintsrow PRIVATE src/cpu_gate.cpp)
    set_source_files_properties(src/cpu_gate.cpp PROPERTIES COMPILE_OPTIONS "-march=x86-64;-mtune=generic")
    target_link_options(saintsrow PRIVATE "LINKER:/ENTRY:sr_cpu_gate_entry")
elseif(SR_CPU_LEVEL_USED STREQUAL "v2" AND SR_COMPAT_EXE)
    # SR_COMPAT_EXE=ON: the extra exe for old CPUs that a v3 saintsrow.exe
    # starts (cpu_gate.cpp). Otherwise (Setup on an older CPU, auto) this
    # is the game's own saintsrow.exe.
    set_target_properties(saintsrow PROPERTIES OUTPUT_NAME saintsrow_compat)
endif()
# saintsrow.map lets the built-in profiler name functions.
target_link_options(saintsrow PRIVATE "LINKER:/MAP:saintsrow.map" "LINKER:/STACK:16777216")

# SaintsRebornOnline.dll: the Epic part of the online layer (EOS virtual LAN,
# Live lobbies, invites, friends, chat), only with the Epic SDK. It goes in
# the online pack next to saintsrow.exe, which loads it at run time
# (src/online/online_dll.h). Plain C++ without the SDK or the game's CPU
# options: the one DLL in the pack runs with every player's build.
if(SR_EOS_FOUND)
    add_library(sr_online SHARED src/online/eos_lan.cpp src/online/eos_lan_dll.cpp)
    target_include_directories(sr_online PRIVATE ${SR_EOS}/SDK/Include)
    target_compile_definitions(sr_online PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
    target_compile_options(sr_online PRIVATE -fno-char8_t)
    target_link_libraries(sr_online PRIVATE ws2_32)
    set_target_properties(sr_online PROPERTIES OUTPUT_NAME "SaintsRebornOnline" PREFIX "")
    add_dependencies(saintsrow sr_online)
endif()

# ---------------------------------------------------------------------------
# Whompay's Mod Loader launcher
# ---------------------------------------------------------------------------
add_executable(WhompaysModLoader WIN32
    launcher/launcher.cpp
    src/wml/mod_list.cpp
    res/modloader.rc)
target_include_directories(WhompaysModLoader PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_definitions(WhompaysModLoader PRIVATE _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
target_compile_options(WhompaysModLoader PRIVATE -fno-char8_t)
target_link_libraries(WhompaysModLoader PRIVATE user32 gdi32 comctl32 shell32 ole32 uxtheme)

# Example native mod (built so the examples folder has a ready-to-use DLL).
add_library(example_native_mod SHARED ../modding/examples/ExampleNative/example_native.c)
target_include_directories(example_native_mod PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../modding/include)
set_target_properties(example_native_mod PROPERTIES OUTPUT_NAME "ExampleNative" PREFIX "")

# Native mods built with the game. They see the game's registers through
# rex/ppc/context.h (PPCContext, the layout of WmlContext), so they are built
# against this SDK and must be rebuilt with it. (rex::sdk defines NOMINMAX and
# WIN32_LEAN_AND_MEAN, which the mods also define for their own builds.)
add_library(whompays_trainer SHARED ../modding/mods/WhompaysTrainer/trainer.cpp)
target_include_directories(whompays_trainer PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../modding/include)
target_link_libraries(whompays_trainer PRIVATE rex::sdk user32 gdi32)
target_compile_options(whompays_trainer PRIVATE -msse4.1 -Wno-macro-redefined)
set_target_properties(whompays_trainer PROPERTIES OUTPUT_NAME "WhompaysTrainer" PREFIX "")

# Co-op (built in: dist/core/WhompaysCoop). Online co-op by join code needs the
# Epic Online Services SDK (SR_EOS = folder with SDK\ and eos.ini, kept out of
# the repository); without it co-op works by direct IP only.
add_library(whompays_coop SHARED ../core/WhompaysCoop/coop.cpp)
target_include_directories(whompays_coop PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../modding/include)
target_compile_definitions(whompays_coop PRIVATE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(whompays_coop PRIVATE rex::sdk ws2_32 user32)
target_compile_options(whompays_coop PRIVATE -msse4.1 -Wno-macro-redefined)
if(SR_EOS_FOUND)
    target_compile_definitions(whompays_coop PRIVATE WHOMPAYS_EOS)
    target_include_directories(whompays_coop PRIVATE ${SR_EOS}/SDK/Include)
endif()
set_target_properties(whompays_coop PROPERTIES OUTPUT_NAME "WhompaysCoop" PREFIX "")

# Co-op's unit tests (no game), not part of the normal build: the target
# whompays_coop_tests builds and runs them (core/WhompaysCoop/Build.ps1 -Test).
# native_test compiles coop.cpp itself, so it checks the PPCContext of this SDK.
set(COOP_TESTS clothing_test net_test world_test)
foreach(t IN LISTS COOP_TESTS)
    add_executable(coop_${t} EXCLUDE_FROM_ALL ../core/WhompaysCoop/tests/${t}.cpp)
endforeach()
target_link_libraries(coop_net_test PRIVATE ws2_32)
add_executable(coop_native_test EXCLUDE_FROM_ALL ../core/WhompaysCoop/native_test.cpp)
target_include_directories(coop_native_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../modding/include)
target_link_libraries(coop_native_test PRIVATE rex::sdk ws2_32 user32)
target_compile_options(coop_native_test PRIVATE -msse4.1 -Wno-macro-redefined)
list(APPEND COOP_TESTS native_test)
set(COOP_TEST_RUNS COMMAND coop_clothing_test COMMAND coop_net_test COMMAND coop_world_test COMMAND coop_native_test)
if(SR_EOS_FOUND)
    # Only the rules that need no Epic login (eos_test --self).
    add_executable(coop_eos_test EXCLUDE_FROM_ALL ../core/WhompaysCoop/eos_test.cpp)
    target_compile_definitions(coop_eos_test PRIVATE WHOMPAYS_EOS)
    target_include_directories(coop_eos_test PRIVATE ${SR_EOS}/SDK/Include)
    target_link_libraries(coop_eos_test PRIVATE ws2_32)
    list(APPEND COOP_TESTS eos_test)
    list(APPEND COOP_TEST_RUNS COMMAND coop_eos_test --self)
endif()
foreach(t IN LISTS COOP_TESTS)
    target_compile_definitions(coop_${t} PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(coop_${t} PRIVATE -UNDEBUG)  # (their asserts check in Release too)
endforeach()
add_custom_target(whompays_coop_tests ${COOP_TEST_RUNS} VERBATIM)

# Zombies (built in: multiplayer Mode "Zombies"). Built next to its mod.ini in
# core/Zombies, so setup's copy of core\ into dist takes it along.
add_library(zombies SHARED ../core/Zombies/zombies.cpp)
target_include_directories(zombies PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../modding/include)
target_compile_definitions(zombies PRIVATE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(zombies PRIVATE rex::sdk)
target_compile_options(zombies PRIVATE -msse4.1 -Wno-macro-redefined)
set_target_properties(zombies PROPERTIES OUTPUT_NAME "Zombies" PREFIX "")
add_custom_command(TARGET zombies POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:zombies>
            ${CMAKE_CURRENT_SOURCE_DIR}/../core/Zombies/Zombies.dll)

# Keyboard/mouse button pictures: setup runs glyphgen on the player's own game
# files to make dist/kbm_ui.bin (see tools/glyphgen/README.md).
add_executable(glyphgen ../tools/glyphgen/glyphgen.cpp src/wml/packfile.cpp)
target_include_directories(glyphgen PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/wml)
target_compile_definitions(glyphgen PRIVATE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(glyphgen PRIVATE wml_zlib)

# Clothes fix: setup runs clothesfix on the player's own game files to make
# dist/core/ClothesFix/clothes.bin (see tools/clothesfix/README.md).
add_executable(clothesfix ../tools/clothesfix/clothesfix.cpp src/wml/packfile.cpp)
target_include_directories(clothesfix PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/wml)
target_compile_definitions(clothesfix PRIVATE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(clothesfix PRIVATE wml_zlib)
