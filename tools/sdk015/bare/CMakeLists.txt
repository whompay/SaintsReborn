# SDK v0.15 port, stage 1: the bare title. Stock rexglue v0.15 + the recompiled
# game + the four manifest mid-function hooks, nothing else (no overlays, mods,
# co-op or renderer bridge). Built by tools/sdk015/stage1.ps1 from a copy in
# build/sdk015-bare, next to the generated manifest.
cmake_minimum_required(VERSION 3.25)
project(saintsrow LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(rexglue 0.15.0 REQUIRED CONFIG)
rexglue_project(saintsrow OUTPUT_DIR generated/default)

# OBJECT and never STATIC, an archive drops the REX_EXPORT symbols.
add_library(saintsrow_common OBJECT src/saintsrow_hooks.cpp)
rexglue_setup_host_library(saintsrow_common)

add_executable(saintsrow WIN32 src/main.cpp)
rexglue_setup_target(saintsrow)
target_link_libraries(saintsrow PRIVATE saintsrow_common)
