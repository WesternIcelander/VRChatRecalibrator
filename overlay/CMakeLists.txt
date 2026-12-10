# Dashboard overlay: vrchatrecal_overlay.exe (Windows subsystem, no console).
add_executable(vrchatrecal_overlay WIN32
    main.cpp
    options.h
    offline.cpp
    driver_link.h
    driver_link.cpp
    input.h
    input.cpp
    log.h
    log.cpp
    png_writer.h
    png_writer.cpp
    renderer_d3d11.h
    renderer_d3d11.cpp
    ui.h
    ui.cpp)
target_link_libraries(vrchatrecal_overlay PRIVATE
    vrcr_common vrcr_ipc_client vrcr_options openvr_api imgui
    windowscodecs ole32 shell32)
vrcr_copy_openvr_dll(vrchatrecal_overlay)
# Dev builds run from build/bin/<Config>/: put the thumbnail where the
# overlay looks for it (resources/ next to the exe; the package has it in
# ../../resources/).
add_custom_command(TARGET vrchatrecal_overlay POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:vrchatrecal_overlay>/resources"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/resources/thumbnail.png"
            "$<TARGET_FILE_DIR:vrchatrecal_overlay>/resources/"
    VERBATIM)
