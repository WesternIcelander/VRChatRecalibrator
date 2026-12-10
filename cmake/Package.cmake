# `package` target: assembles the installable driver folder
#   build/package/vrchatrecal/
#     driver.vrdrivermanifest
#     bin/win64/driver_vrchatrecal.dll
#     bin/win64/vrchatrecal_overlay.exe
#     bin/win64/openvr_api.dll
#     resources/thumbnail.png
#     resources/settings/default.vrsettings
# The folder is recreated from scratch on every run, so no stale files remain.

set(VRCR_PACKAGE_DIR "${CMAKE_BINARY_DIR}/package/vrchatrecal")

add_custom_target(package
    COMMAND ${CMAKE_COMMAND} -E rm -rf "${VRCR_PACKAGE_DIR}"
    COMMAND ${CMAKE_COMMAND} -E make_directory
            "${VRCR_PACKAGE_DIR}/bin/win64"
            "${VRCR_PACKAGE_DIR}/resources/settings"
    COMMAND ${CMAKE_COMMAND} -E copy
            "${CMAKE_SOURCE_DIR}/package/driver.vrdrivermanifest" "${VRCR_PACKAGE_DIR}/"
    COMMAND ${CMAKE_COMMAND} -E copy
            "$<TARGET_FILE:driver_vrchatrecal>"
            "$<TARGET_FILE:vrchatrecal_overlay>"
            "${OPENVR_API_DLL}"
            "${VRCR_PACKAGE_DIR}/bin/win64/"
    COMMAND ${CMAKE_COMMAND} -E copy
            "${CMAKE_SOURCE_DIR}/overlay/resources/thumbnail.png" "${VRCR_PACKAGE_DIR}/resources/"
    COMMAND ${CMAKE_COMMAND} -E copy
            "${CMAKE_SOURCE_DIR}/package/resources/settings/default.vrsettings"
            "${VRCR_PACKAGE_DIR}/resources/settings/"
    DEPENDS driver_vrchatrecal vrchatrecal_overlay
    COMMENT "Assembling ${VRCR_PACKAGE_DIR}"
    VERBATIM)

# `zip` target: build/vrchatrecal-<version>.zip with the driver folder
# (vrchatrecal/, from the `package` target) and the user documentation.
# Release builds only (no debug commands); fails for other configurations.
set(VRCR_ZIP "${CMAKE_BINARY_DIR}/vrchatrecal-${PROJECT_VERSION}.zip")
add_custom_target(zip
    COMMAND ${CMAKE_COMMAND}
            -DCONFIG=$<CONFIG>
            "-DPACKAGE_PARENT=${CMAKE_BINARY_DIR}/package"
            "-DZIP=${VRCR_ZIP}"
            "-DDOCS=${CMAKE_SOURCE_DIR}/README.md$<SEMICOLON>${CMAKE_SOURCE_DIR}/docs/INSTALL.md$<SEMICOLON>${CMAKE_SOURCE_DIR}/docs/USER_GUIDE.md"
            -P "${CMAKE_SOURCE_DIR}/cmake/MakeZip.cmake"
    COMMENT "Creating ${VRCR_ZIP}"
    VERBATIM)
add_dependencies(zip package)
