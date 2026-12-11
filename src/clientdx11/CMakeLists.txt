cmake_minimum_required(VERSION 3.16)
project(InGameTranslatorClientDX VERSION 2.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(IGT_CLIENT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../clientvk")
set(IGT_CORE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../core")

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

# Core library (shared from src/core)
add_subdirectory("${IGT_CORE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/igt_core")

# DirectX 11 Proxy Hook DLL (d3d11.dll)
add_library(igt_d3d11 SHARED
    src/dll_main.cpp
    src/hook.cpp
    src/renderer.cpp
    d3d11.def
    src/overlay_renderer.cpp
    src/imgui_overlay.cpp
)
target_include_directories(igt_d3d11 PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${IGT_CLIENT_DIR}/third_party"
)
target_compile_definitions(igt_d3d11 PRIVATE NOMINMAX)
target_link_libraries(igt_d3d11 PRIVATE
    igt_core
    igt_dx_imgui
    d3d11
    dxgi
    d3dcompiler
    user32
    gdi32
)
set_target_properties(igt_d3d11 PROPERTIES
    PREFIX ""
    OUTPUT_NAME "d3d11"
    ARCHIVE_OUTPUT_NAME "igt_d3d11"
    SUFFIX ".dll"
)
if(MINGW)
    target_link_options(igt_d3d11 PRIVATE
        -static-libgcc
        -static-libstdc++
        -Wl,-Bstatic -lstdc++ -lpthread -Wl,-Bdynamic
    )
endif()
