# Code shared by driver, overlay, tools and unit tests.
# Later steps add ipc_protocol.h, pose_math.*, snapshot.*, config.* here.
add_library(vrcr_common STATIC
    version.h
    version.cpp)
target_include_directories(vrcr_common PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(vrcr_common
    PUBLIC vrcr_options nlohmann_json)
