# TEST ONLY, never shipped: a virtual SteamVR driver (driver_testrig.dll).
add_library(driver_testrig SHARED
    driver_testrig.cpp)
target_link_libraries(driver_testrig PRIVATE
    vrcr_common vrcr_options openvr_headers)

# `testrig_package` assembles a registrable driver folder:
#   build/testrig/testrig/driver.vrdrivermanifest
#   build/testrig/testrig/bin/win64/driver_testrig.dll
# Register with: vrpathreg adddriver <build>/testrig/testrig
set(VRCR_TESTRIG_DIR "${CMAKE_BINARY_DIR}/testrig/testrig" CACHE INTERNAL "")
add_custom_target(testrig_package ALL
    COMMAND ${CMAKE_COMMAND} -E rm -rf "${VRCR_TESTRIG_DIR}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${VRCR_TESTRIG_DIR}/bin/win64"
    COMMAND ${CMAKE_COMMAND} -E copy
            "${CMAKE_CURRENT_SOURCE_DIR}/driver.vrdrivermanifest" "${VRCR_TESTRIG_DIR}/"
    COMMAND ${CMAKE_COMMAND} -E copy
            "$<TARGET_FILE:driver_testrig>" "${VRCR_TESTRIG_DIR}/bin/win64/"
    DEPENDS driver_testrig
    COMMENT "Assembling ${VRCR_TESTRIG_DIR}"
    VERBATIM)
