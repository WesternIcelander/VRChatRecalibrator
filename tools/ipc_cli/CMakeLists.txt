add_executable(ipc_cli
    main.cpp)
target_link_libraries(ipc_cli PRIVATE
    vrcr_common vrcr_options openvr_api)
vrcr_copy_openvr_dll(ipc_cli)
