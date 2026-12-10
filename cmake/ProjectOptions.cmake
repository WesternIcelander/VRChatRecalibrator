# Compile options for our own targets (not for third-party code).
add_library(vrcr_options INTERFACE)
target_compile_options(vrcr_options INTERFACE /W4 /permissive- /utf-8 /Zc:__cplusplus)
target_compile_definitions(vrcr_options INTERFACE
    WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS
    VRCR_VERSION="${PROJECT_VERSION}")

# Copy openvr_api.dll next to an app's executable after it is built,
# so tools and the overlay run straight from build/bin/<Config>/.
function(vrcr_copy_openvr_dll target)
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${OPENVR_API_DLL}" "$<TARGET_FILE_DIR:${target}>"
        VERBATIM)
endfunction()
