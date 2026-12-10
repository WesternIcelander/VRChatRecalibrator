# Code shared by driver, overlay, tools and unit tests.
# Later steps add ipc_protocol.h here.
add_library(vrcr_common STATIC
    version.h
    version.cpp
    pose_math.h
    pose_math.cpp
    pose_math_driver.h
    config.h
    config.cpp
    snapshot.h
    snapshot.cpp)
target_include_directories(vrcr_common PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
# openvr_headers: only for pose_math_driver.h (header-only DriverPose_t adapter).
target_link_libraries(vrcr_common
    PUBLIC vrcr_options nlohmann_json openvr_headers)
