# pdc_protour - ReXGlue Recompiled Project
#
# The SDK package provides rexglue_project and the rexglue_setup_* functions.

cmake_minimum_required(VERSION 3.25)
project(pdc_protour LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if (REXSDK_DIR)
  add_subdirectory("${REXSDK_DIR}" rexglue-sdk)
else ()
  find_package(rexglue 0.15.0 REQUIRED CONFIG)
endif ()
rexglue_project(pdc_protour OUTPUT_DIR generated/default)

# Host sources. src/main.cpp stays on the executable.
set(PDCPROTOUR_HOST_SOURCES src/pdc_protour_hooks.cpp src/online_ui.cpp)

# OBJECT and never STATIC, an archive drops the REX_EXPORT symbols.
add_library(pdc_protour_common OBJECT ${PDCPROTOUR_HOST_SOURCES})
rexglue_setup_host_library(pdc_protour_common)

if (WIN32)
  add_executable(pdc_protour WIN32 src/main.cpp src/gui_patch.cpp src/walkout_patch.cpp)
else ()
  add_executable(pdc_protour src/main.cpp src/gui_patch.cpp src/walkout_patch.cpp)
endif ()

rexglue_setup_target(pdc_protour)
target_link_libraries(pdc_protour PRIVATE pdc_protour_common)
if (WIN32)
  target_link_libraries(pdc_protour PRIVATE ws2_32 gdiplus xinput)
endif ()
