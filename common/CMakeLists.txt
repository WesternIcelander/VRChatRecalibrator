# Code shared by driver, overlay, tools and unit tests.
add_library(vrcr_common STATIC
    version.h
    version.cpp
    pose_math.h
    pose_math.cpp
    pose_math_driver.h
    config.h
    config.cpp
    snapshot.h
    snapshot.cpp
    ipc_protocol.h
    ipc_protocol.cpp
    chaperone.h
    chaperone.cpp)
target_include_directories(vrcr_common PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
# openvr_headers: only for pose_math_driver.h (header-only DriverPose_t adapter).
target_link_libraries(vrcr_common
    PUBLIC vrcr_options nlohmann_json openvr_headers)
# Debug-only IPC commands (`activate`, see ipc_protocol.h). PUBLIC so the
# driver and tools that link vrcr_common agree on ipc::kDebugCommandsEnabled.
target_compile_definitions(vrcr_common PUBLIC $<$<CONFIG:Debug>:VRCR_DEBUG_COMMANDS>)

# Client of the driver pipe (Windows named pipe), for the overlay and ipc_cli.
add_library(vrcr_ipc_client STATIC
    ipc_client.h
    ipc_client.cpp)
target_include_directories(vrcr_ipc_client PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(vrcr_ipc_client PUBLIC vrcr_common vrcr_options)
