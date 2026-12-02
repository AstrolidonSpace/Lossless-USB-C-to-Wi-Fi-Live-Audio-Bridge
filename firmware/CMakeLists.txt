cmake_minimum_required(VERSION 3.16)

# Ensure native ESP-IDF / VS Code ESP-IDF Extension discovers src/ as a component
# (PlatformIO passes src/ automatically; guard avoids duplicate registration)
if(NOT DEFINED EXTRA_COMPONENT_DIRS OR NOT "${EXTRA_COMPONENT_DIRS}" MATCHES "src")
    list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/src")
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(esp32s3_wifi_audio_bridge)

# Expose project's tusb_config.h and usb_descriptors.h to the espressif__tinyusb component
idf_build_get_property(_build_components BUILD_COMPONENTS)
if("espressif__tinyusb" IN_LIST _build_components)
    idf_component_get_property(tusb_lib espressif__tinyusb COMPONENT_LIB)
    if(tusb_lib)
        target_include_directories(${tusb_lib} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/src/include")
    endif()
endif()
