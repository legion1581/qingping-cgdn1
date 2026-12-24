cmake_minimum_required(VERSION 3.16)
set(PROJECT_VER "0.2.35")
# The trial build (tools/dev.sh fw with PROBE=...) is labelled as such in its app description.
if(DEFINED ENV{CGDN1_VER_SUFFIX})
  string(APPEND PROJECT_VER "$ENV{CGDN1_VER_SUFFIX}")
endif()

# esp-homekit-sdk (github.com/espressif/esp-homekit-sdk), checked out by tools/dev.sh at a
# pinned commit; HOMEKIT_SDK points at it.
if(NOT DEFINED ENV{HOMEKIT_SDK})
  message(FATAL_ERROR "HOMEKIT_SDK is not set (tools/dev.sh fw sets it)")
endif()
set(EXTRA_COMPONENT_DIRS $ENV{HOMEKIT_SDK}/components/homekit)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(cgdn1)
