# Dashboard overlay: vrchatrecal_overlay.exe (Windows subsystem, no console).
add_executable(vrchatrecal_overlay WIN32
    main.cpp)
target_link_libraries(vrchatrecal_overlay PRIVATE
    vrcr_common vrcr_options openvr_api imgui)
vrcr_copy_openvr_dll(vrchatrecal_overlay)
