# SDK v0.15 port, stage 4: the bare title (tools/sdk015/bare) + the native
# renderer bridge's project side (project/src/native_renderer_bridge.cpp and
# the .inc files it includes) + the hooks that feed it (src/bridge_hooks.cpp).
# Built by tools/sdk015/bare_gpu/build.ps1 from a copy in build/sdk015-gpu.
cmake_minimum_required(VERSION 3.25)
project(saintsrow LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(rexglue 0.15.0 REQUIRED CONFIG)
rexglue_project(saintsrow OUTPUT_DIR generated/default)

# OBJECT and never STATIC, an archive drops the REX_EXPORT symbols.
add_library(saintsrow_common OBJECT src/saintsrow_hooks.cpp src/bridge_hooks.cpp
                                    src/native_renderer_bridge.cpp)
rexglue_setup_host_library(saintsrow_common)
# As project/CMakeLists.txt does for the game.
target_compile_definitions(saintsrow_common PRIVATE _CRT_SECURE_NO_WARNINGS)

add_executable(saintsrow WIN32 src/main.cpp)
rexglue_setup_target(saintsrow)
target_link_libraries(saintsrow PRIVATE saintsrow_common)
