# Third-party dependencies, fetched with FetchContent and pinned to release tags.
# Archives (not git clones) keep the download small and the hashes make it reproducible.
# SOURCE_SUBDIR points at a non-existent folder so upstream CMakeLists are never
# added; we define our own small targets below instead.

include(FetchContent)

FetchContent_Declare(openvr
    URL https://github.com/ValveSoftware/openvr/archive/refs/tags/v2.18.4.tar.gz
    URL_HASH SHA256=1c26aedd0f65f70e654cbf8bc6cee1cec7d9047c240ae8cb0bb86ac7f0bc4462
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR _no_cmake_)

FetchContent_Declare(minhook
    URL https://github.com/TsudaKageyu/minhook/archive/refs/tags/v1.3.4.tar.gz
    URL_HASH SHA256=1aebeae4ca898330c507860acc2fca2eb335fe446a3a2b8444c3bf8b2660a14e
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR _no_cmake_)

FetchContent_Declare(nlohmann_json
    URL https://github.com/nlohmann/json/releases/download/v3.12.0/include.zip
    URL_HASH SHA256=b8cb0ef2dd7f57f18933997c9934bb1fa962594f701cd5a8d3c2c80541559372
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR _no_cmake_)

FetchContent_Declare(imgui
    URL https://github.com/ocornut/imgui/archive/refs/tags/v1.93.1.tar.gz
    URL_HASH SHA256=ab054563b427b32d3096a1bd975813d355aaabecfeb537f13cfda9d1dedfe2af
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR _no_cmake_)

FetchContent_Declare(doctest
    URL https://github.com/doctest/doctest/archive/refs/tags/v2.5.3.tar.gz
    URL_HASH SHA256=174ebc4e769928959614789c5b4e9c3d0a0f81a62bb608756b127bfebfb21331
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR _no_cmake_)

FetchContent_MakeAvailable(openvr minhook nlohmann_json imgui doctest)

# --- OpenVR ---------------------------------------------------------------
# openvr_headers: headers only (driver side; drivers must not link openvr_api).
add_library(openvr_headers INTERFACE)
target_include_directories(openvr_headers SYSTEM INTERFACE "${openvr_SOURCE_DIR}/headers")

# openvr_api: prebuilt client library for apps (overlay, tools).
set(OPENVR_API_DLL "${openvr_SOURCE_DIR}/bin/win64/openvr_api.dll" CACHE INTERNAL "")
add_library(openvr_api SHARED IMPORTED GLOBAL)
set_target_properties(openvr_api PROPERTIES
    IMPORTED_LOCATION "${OPENVR_API_DLL}"
    IMPORTED_IMPLIB "${openvr_SOURCE_DIR}/lib/win64/openvr_api.lib")
target_link_libraries(openvr_api INTERFACE openvr_headers)

# --- MinHook (static, built from source) ----------------------------------
add_library(minhook STATIC
    "${minhook_SOURCE_DIR}/src/buffer.c"
    "${minhook_SOURCE_DIR}/src/hook.c"
    "${minhook_SOURCE_DIR}/src/trampoline.c"
    "${minhook_SOURCE_DIR}/src/hde/hde64.c")
target_include_directories(minhook SYSTEM PUBLIC "${minhook_SOURCE_DIR}/include")
set_target_properties(minhook PROPERTIES FOLDER deps)

# --- nlohmann/json (header only) ------------------------------------------
add_library(nlohmann_json INTERFACE)
target_include_directories(nlohmann_json SYSTEM INTERFACE "${nlohmann_json_SOURCE_DIR}/single_include")
add_library(nlohmann_json::nlohmann_json ALIAS nlohmann_json)

# --- Dear ImGui (static, core + D3D11 renderer backend) -------------------
add_library(imgui STATIC
    "${imgui_SOURCE_DIR}/imgui.cpp"
    "${imgui_SOURCE_DIR}/imgui_draw.cpp"
    "${imgui_SOURCE_DIR}/imgui_tables.cpp"
    "${imgui_SOURCE_DIR}/imgui_widgets.cpp"
    "${imgui_SOURCE_DIR}/imgui_demo.cpp"
    "${imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp")
target_include_directories(imgui SYSTEM PUBLIC "${imgui_SOURCE_DIR}" "${imgui_SOURCE_DIR}/backends")
target_link_libraries(imgui PUBLIC d3d11 dxgi d3dcompiler)
set_target_properties(imgui PROPERTIES FOLDER deps)

# --- doctest (header only, unit tests) -------------------------------------
add_library(doctest INTERFACE)
target_include_directories(doctest SYSTEM INTERFACE "${doctest_SOURCE_DIR}")
