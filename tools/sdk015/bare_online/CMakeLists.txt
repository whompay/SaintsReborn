# SDK v0.15 port, stage 5: the bare title (tools/sdk015/bare) plus the online
# layer from project/src/online. Built by tools/sdk015/stage5.ps1 from a copy
# in build/sdk015-online, next to the generated manifest.
cmake_minimum_required(VERSION 3.25)
project(saintsrow LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(rexglue 0.15.0 REQUIRED CONFIG)
rexglue_project(saintsrow OUTPUT_DIR generated/default)

# The online layer: project/src/online (SR_PROJECT_SRC is set by stage5.ps1).
# Epic Online Services is optional: without SR_EOS (a folder holding
# SDK\Include\eos_sdk.h) the layer builds without Epic, like v0.10's
# eos_lan_off.cpp.
set(SR_PROJECT_SRC "" CACHE PATH "project/src of the Saints Reborn checkout")
set(SR_EOS "" CACHE PATH "Epic Online Services SDK folder (optional)")
set(SR_ONLINE ${SR_PROJECT_SRC}/online)
set(SR_ONLINE_SOURCES
    ${SR_ONLINE}/online_core.cpp
    ${SR_ONLINE}/online_identity.cpp
    ${SR_ONLINE}/lan.cpp
    ${SR_ONLINE}/xam_msg_online.cpp
    ${SR_ONLINE}/xam_net_online.cpp
    ${SR_ONLINE}/xam_notify_online.cpp
    ${SR_ONLINE}/xam_user_online.cpp
    ${SR_ONLINE}/xgi_live.cpp
    ${SR_ONLINE}/xlivebase_live.cpp)
if(SR_EOS AND EXISTS "${SR_EOS}/SDK/Include/eos_sdk.h")
    list(APPEND SR_ONLINE_SOURCES ${SR_ONLINE}/eos_lan.cpp)
    message(STATUS "saintsrow: EOS virtual LAN on (${SR_EOS})")
else()
    list(APPEND SR_ONLINE_SOURCES ${SR_ONLINE}/eos_lan_off.cpp)
    message(STATUS "saintsrow: EOS SDK not found, online play over Epic is off")
endif()

# OBJECT and never STATIC, an archive drops the REX_EXPORT symbols.
add_library(saintsrow_common OBJECT src/saintsrow_hooks.cpp ${SR_ONLINE_SOURCES})
rexglue_setup_host_library(saintsrow_common)
target_include_directories(saintsrow_common PRIVATE ${SR_PROJECT_SRC})
if(SR_EOS AND EXISTS "${SR_EOS}/SDK/Include/eos_sdk.h")
    target_include_directories(saintsrow_common PRIVATE ${SR_EOS}/SDK/Include)
endif()
target_compile_definitions(saintsrow_common PRIVATE _CRT_SECURE_NO_WARNINGS)
target_link_libraries(saintsrow_common PRIVATE ws2_32 bcrypt winhttp)

add_executable(saintsrow WIN32 src/main.cpp)
rexglue_setup_target(saintsrow)
target_include_directories(saintsrow PRIVATE ${SR_PROJECT_SRC})
target_link_libraries(saintsrow PRIVATE saintsrow_common)
