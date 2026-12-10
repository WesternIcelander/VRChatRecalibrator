cmake_minimum_required(VERSION 3.24)

project(VRChatRecalibrator VERSION 0.1.0 LANGUAGES C CXX)

if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "VRChatRecalibrator builds only with MSVC for x64.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Static MSVC runtime everywhere (the driver DLL must not depend on a VC++
# redistributable; all linked libraries have to use the same runtime).
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Executables and DLLs of the dev build land in build/bin/<Config>/.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

list(APPEND CMAKE_MODULE_PATH "${CMAKE_SOURCE_DIR}/cmake")
include(Dependencies)   # openvr_headers, openvr_api, minhook, nlohmann_json, imgui, doctest
include(ProjectOptions) # vrcr_options, vrcr_copy_openvr_dll()

enable_testing()

add_subdirectory(common)
add_subdirectory(driver)
add_subdirectory(overlay)
add_subdirectory(testrig)
add_subdirectory(tools/ipc_cli)
add_subdirectory(tools/vrprobe)
add_subdirectory(tests/unit)

include(Package)        # `package` target -> build/package/vrchatrecal/
