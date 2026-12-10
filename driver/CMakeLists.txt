# The SteamVR driver DLL: driver_vrchatrecal.dll.
# Drivers use only openvr_driver.h; they must not link openvr_api.
include("${CMAKE_CURRENT_SOURCE_DIR}/driver_core.cmake") # vrcr_driver_core

add_library(driver_vrchatrecal SHARED
    driver_main.cpp
    controller.h
    controller.cpp
    device_map.h
    device_map.cpp
    hooks.h
    hooks.cpp
    log.h
    log.cpp
    overlay_launcher.h
    overlay_launcher.cpp
    trigger_watch.h
    trigger_watch.cpp)
target_include_directories(driver_vrchatrecal PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(driver_vrchatrecal PRIVATE
    vrcr_driver_core vrcr_common vrcr_options openvr_headers minhook shell32 ole32)
