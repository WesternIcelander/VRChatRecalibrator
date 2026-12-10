# vrcr_driver_core: the driver's logic that doesn't need the OpenVR runtime
# (state machine, IPC server, pose store, recorder, replay, trigger state and
# logic), so it can be unit-tested in-process. Included from driver/CMakeLists.txt and
# tests/unit (whichever comes first defines the target):
#   include("${CMAKE_SOURCE_DIR}/driver/driver_core.cmake")
#   target_link_libraries(driver_vrchatrecal PRIVATE vrcr_driver_core)
if(NOT TARGET vrcr_driver_core)
    add_library(vrcr_driver_core STATIC
        "${CMAKE_CURRENT_LIST_DIR}/state_machine.h"
        "${CMAKE_CURRENT_LIST_DIR}/state_machine.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/ipc_server.h"
        "${CMAKE_CURRENT_LIST_DIR}/ipc_server.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/pose_state.h"
        "${CMAKE_CURRENT_LIST_DIR}/pose_state.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/recorder.h"
        "${CMAKE_CURRENT_LIST_DIR}/recorder.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/replay.h"
        "${CMAKE_CURRENT_LIST_DIR}/replay.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/trigger_state.h"
        "${CMAKE_CURRENT_LIST_DIR}/trigger_state.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/trigger_logic.h"
        "${CMAKE_CURRENT_LIST_DIR}/trigger_logic.cpp")
    target_include_directories(vrcr_driver_core PUBLIC "${CMAKE_CURRENT_LIST_DIR}")
    target_link_libraries(vrcr_driver_core PUBLIC vrcr_common vrcr_options openvr_headers)
endif()
