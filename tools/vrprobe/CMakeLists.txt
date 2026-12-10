add_executable(vrprobe
    main.cpp
    # PNG writing (overlay image dumps) is shared with the overlay.
    ${CMAKE_SOURCE_DIR}/overlay/png_writer.h
    ${CMAKE_SOURCE_DIR}/overlay/png_writer.cpp)
target_include_directories(vrprobe PRIVATE "${CMAKE_SOURCE_DIR}/overlay")
target_link_libraries(vrprobe PRIVATE
    vrcr_common vrcr_options openvr_api windowscodecs ole32)
vrcr_copy_openvr_dll(vrprobe)
