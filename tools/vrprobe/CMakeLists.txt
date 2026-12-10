add_executable(vrprobe
    main.cpp)
target_link_libraries(vrprobe PRIVATE
    vrcr_common vrcr_options openvr_api)
vrcr_copy_openvr_dll(vrprobe)
