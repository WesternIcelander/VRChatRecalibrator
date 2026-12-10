# TEST ONLY, never shipped: a virtual SteamVR driver (driver_testrig.dll).
add_library(driver_testrig SHARED
    driver_testrig.cpp
    pipe_server.h
    pipe_server.cpp)
target_link_libraries(driver_testrig PRIVATE
    vrcr_common vrcr_options openvr_headers nlohmann_json)

# `testrig_package` assembles a registrable driver folder:
#   build/testrig/testrig/driver.vrdrivermanifest
#   build/testrig/testrig/bin/win64/driver_testrig.dll
#   build/testrig/testrig/resources/settings/default.vrsettings
#   build/testrig/testrig/resources/input/*.json
#   build/testrig/testrig/presets/*.json
# Register with: vrpathreg adddriver <build>/testrig/testrig
# (scripts/steamvr-test.ps1 does this for test runs.)
set(VRCR_TESTRIG_DIR "${CMAKE_BINARY_DIR}/testrig/testrig" CACHE INTERNAL "")
file(GLOB VRCR_TESTRIG_PRESETS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/presets/*.json")
file(GLOB VRCR_TESTRIG_INPUT CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/resources/input/*.json")
set(VRCR_TESTRIG_SETTINGS "${CMAKE_CURRENT_SOURCE_DIR}/resources/settings/default.vrsettings")
add_custom_target(testrig_package ALL
    COMMAND ${CMAKE_COMMAND} -E rm -rf "${VRCR_TESTRIG_DIR}"
    COMMAND ${CMAKE_COMMAND} -E make_directory
            "${VRCR_TESTRIG_DIR}/bin/win64"
            "${VRCR_TESTRIG_DIR}/presets"
            "${VRCR_TESTRIG_DIR}/resources/settings"
            "${VRCR_TESTRIG_DIR}/resources/input"
    COMMAND ${CMAKE_COMMAND} -E copy
            "${CMAKE_CURRENT_SOURCE_DIR}/driver.vrdrivermanifest" "${VRCR_TESTRIG_DIR}/"
    COMMAND ${CMAKE_COMMAND} -E copy
            "$<TARGET_FILE:driver_testrig>" "${VRCR_TESTRIG_DIR}/bin/win64/"
    COMMAND ${CMAKE_COMMAND} -E copy ${VRCR_TESTRIG_PRESETS} "${VRCR_TESTRIG_DIR}/presets/"
    COMMAND ${CMAKE_COMMAND} -E copy ${VRCR_TESTRIG_INPUT} "${VRCR_TESTRIG_DIR}/resources/input/"
    COMMAND ${CMAKE_COMMAND} -E copy
            "${VRCR_TESTRIG_SETTINGS}" "${VRCR_TESTRIG_DIR}/resources/settings/"
    DEPENDS driver_testrig ${VRCR_TESTRIG_PRESETS} ${VRCR_TESTRIG_INPUT} ${VRCR_TESTRIG_SETTINGS}
    COMMENT "Assembling ${VRCR_TESTRIG_DIR}"
    VERBATIM)
