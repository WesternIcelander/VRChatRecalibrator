# Unit tests (doctest). Add test_*.cpp files here; one exe, one ctest entry
# per test case is not needed: doctest reports each case in the output.
include("${CMAKE_SOURCE_DIR}/driver/driver_core.cmake") # vrcr_driver_core

add_executable(unit_tests
    test_main.cpp
    test_version.cpp
    test_pose_math.cpp
    test_config.cpp
    test_snapshot.cpp
    test_ipc_protocol.cpp
    test_chaperone.cpp
    test_state_machine.cpp
    test_ipc_server.cpp
    test_recorder.cpp
    test_replay.cpp
    test_trigger.cpp
    temp_dir.h)
target_link_libraries(unit_tests PRIVATE
    vrcr_common vrcr_driver_core vrcr_ipc_client vrcr_options doctest)

add_test(NAME unit_tests COMMAND unit_tests)
