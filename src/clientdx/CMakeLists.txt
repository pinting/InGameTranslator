cmake_minimum_required(VERSION 3.16)
project(InGameTranslatorClientDX VERSION 2.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(IGT_CLIENT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../client")

# Dear ImGui core (shared from src/client/third_party/imgui)
add_library(igt_dx_imgui STATIC
    "${IGT_CLIENT_DIR}/third_party/imgui/imgui.cpp"
    "${IGT_CLIENT_DIR}/third_party/imgui/imgui_draw.cpp"
    "${IGT_CLIENT_DIR}/third_party/imgui/imgui_tables.cpp"
    "${IGT_CLIENT_DIR}/third_party/imgui/imgui_widgets.cpp"
)
set_target_properties(igt_dx_imgui PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)
target_include_directories(igt_dx_imgui PUBLIC
    "${IGT_CLIENT_DIR}/third_party/imgui"
)
target_compile_options(igt_dx_imgui PRIVATE -w)

# Core library (shared from src/client)
add_library(igt_dx_core STATIC
    "${IGT_CLIENT_DIR}/src/config.cpp"
    "${IGT_CLIENT_DIR}/src/logger.cpp"
    "${IGT_CLIENT_DIR}/src/image_encoder.cpp"
    "${IGT_CLIENT_DIR}/src/font_atlas.cpp"
    "${IGT_CLIENT_DIR}/src/http_client.cpp"
    "${IGT_CLIENT_DIR}/src/translate_client.cpp"
    "${IGT_CLIENT_DIR}/src/input.cpp"
)
target_include_directories(igt_dx_core PUBLIC
    "${IGT_CLIENT_DIR}/include"
    "${IGT_CLIENT_DIR}/third_party"
)
target_link_libraries(igt_dx_core PUBLIC winhttp)

# DirectX 11 Proxy Hook DLL (d3d11.dll)
add_library(d3d11 SHARED
    src/DllMain.cpp
    src/DirectXHook.cpp
    src/dx11_renderer.cpp
    src/overlay_renderer_dx11.cpp
    src/imgui_overlay_dx11.cpp
)
target_include_directories(d3d11 PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${IGT_CLIENT_DIR}/include"
    "${IGT_CLIENT_DIR}/third_party"
)
target_link_libraries(d3d11 PRIVATE
    igt_dx_core
    igt_dx_imgui
    d3d11
    dxgi
    d3dcompiler
    user32
    gdi32
)
set_target_properties(d3d11 PROPERTIES
    PREFIX ""
    OUTPUT_NAME "d3d11"
    SUFFIX ".dll"
)
if(MINGW)
    target_link_options(d3d11 PRIVATE
        -static-libgcc
        -static-libstdc++
        -Wl,-Bstatic -lstdc++ -lpthread -Wl,-Bdynamic
    )
endif()
