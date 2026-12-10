# ipc_cli: command line client of the driver pipe (see main.cpp for usage).
add_executable(ipc_cli
    main.cpp)
target_link_libraries(ipc_cli PRIVATE
    vrcr_common vrcr_ipc_client vrcr_options openvr_api)
vrcr_copy_openvr_dll(ipc_cli)
