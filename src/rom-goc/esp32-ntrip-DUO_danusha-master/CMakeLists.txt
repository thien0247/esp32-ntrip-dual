# The following lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.5)

# Firmware version - Change this value to update version across all targets
# Format: MAJOR.MINOR.PATCH (e.g., 1.0.0, 1.1.0, 2.0.0)
set(FIRMWARE_VERSION "1.0.10")

# Include additional local components
set(EXTRA_COMPONENT_DIRS "./button")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# Project name will be set based on target chip
if(DEFINED ENV{IDF_TARGET})
    if($ENV{IDF_TARGET} STREQUAL "esp32")
        project(esp32-ntrip-duo VERSION ${FIRMWARE_VERSION})
    elseif($ENV{IDF_TARGET} STREQUAL "esp32c3")
        project(esp32c3-ntrip-duo VERSION ${FIRMWARE_VERSION})
    elseif($ENV{IDF_TARGET} STREQUAL "esp32s3")
        project(esp32s3-ntrip-duo VERSION ${FIRMWARE_VERSION})
    elseif($ENV{IDF_TARGET} STREQUAL "esp32c6")
        project(esp32c6-ntrip-duo VERSION ${FIRMWARE_VERSION})
    else()
        project(esp32-ntrip-duo VERSION ${FIRMWARE_VERSION})
    endif()
else()
    project(esp32-ntrip-duo VERSION ${FIRMWARE_VERSION})
endif()
