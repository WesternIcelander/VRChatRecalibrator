# The SteamVR driver DLL: driver_vrchatrecal.dll.
# Drivers use only openvr_driver.h; they must not link openvr_api.
add_library(driver_vrchatrecal SHARED
    driver_main.cpp
    device_map.h
    device_map.cpp
    hooks.h
    hooks.cpp
    log.h
    log.cpp
    pose_state.h
    pose_state.cpp)
target_include_directories(driver_vrchatrecal PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(driver_vrchatrecal PRIVATE
    vrcr_common vrcr_options openvr_headers minhook shell32 ole32)
