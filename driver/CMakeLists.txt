# The SteamVR driver DLL: driver_vrchatrecal.dll.
# Drivers use only openvr_driver.h; they must not link openvr_api.
add_library(driver_vrchatrecal SHARED
    driver_main.cpp)
target_link_libraries(driver_vrchatrecal PRIVATE
    vrcr_common vrcr_options openvr_headers minhook)
