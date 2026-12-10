# vrcr_driver_core: the driver's logic that doesn't need the OpenVR runtime
# (state machine, IPC server), so it can be unit-tested in-process. Included
# from tests/unit and, later, from driver/CMakeLists.txt (whichever comes
# first defines the target):
#   include("${CMAKE_SOURCE_DIR}/driver/driver_core.cmake")
#   target_link_libraries(driver_vrchatrecal PRIVATE vrcr_driver_core)
if(NOT TARGET vrcr_driver_core)
    add_library(vrcr_driver_core STATIC
        "${CMAKE_CURRENT_LIST_DIR}/state_machine.h"
        "${CMAKE_CURRENT_LIST_DIR}/state_machine.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/ipc_server.h"
        "${CMAKE_CURRENT_LIST_DIR}/ipc_server.cpp")
    target_include_directories(vrcr_driver_core PUBLIC "${CMAKE_CURRENT_LIST_DIR}")
    target_link_libraries(vrcr_driver_core PUBLIC vrcr_common vrcr_options)
endif()
