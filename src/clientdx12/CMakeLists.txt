cmake_minimum_required(VERSION 3.16)
project(InGameTranslatorClientDX12 VERSION 2.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(IGT_CLIENT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../clientvk")
set(IGT_CORE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../core")

# Dear ImGui core + DX12/Win32 backends
add_library(igt_dx12_imgui STATIC
    "${IGT_CLIENT_DIR}/third_party/imgui/imgui.cpp"
    "${IGT_CLIENT_DIR}/third_party/imgui/imgui_draw.cpp"
    "${IGT_CLIENT_DIR}/third_party/imgui/imgui_tables.cpp"
    "${IGT_CLIENT_DIR}/third_party/imgui/imgui_widgets.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui_backends/imgui_impl_dx12.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui_backends/imgui_impl_win32.cpp"
)
set_target_properties(igt_dx12_imgui PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)
target_include_directories(igt_dx12_imgui PUBLIC
    "${IGT_CLIENT_DIR}/third_party/imgui"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui_backends"
)
target_compile_definitions(igt_dx12_imgui PRIVATE NOMINMAX)
target_compile_options(igt_dx12_imgui PRIVATE -w)

# Core library (shared from src/core)
add_subdirectory("${IGT_CORE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/igt_core")

# DirectX 12 Proxy Hook DLL (d3d12.dll)
add_library(igt_d3d12 SHARED
    src/dll_main.cpp
    src/hook.cpp
    src/renderer.cpp
    d3d12.def
)
target_include_directories(igt_d3d12 PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${IGT_CLIENT_DIR}/third_party"
)
target_compile_definitions(igt_d3d12 PRIVATE NOMINMAX)
target_link_libraries(igt_d3d12 PRIVATE
    igt_core
    igt_dx12_imgui
    d3d12
    dxgi
    d3dcompiler
    user32
    gdi32
)
set_target_properties(igt_d3d12 PROPERTIES
    PREFIX ""
    OUTPUT_NAME "d3d12"
    ARCHIVE_OUTPUT_NAME "igt_d3d12"
    SUFFIX ".dll"
)
if(MINGW)
    target_link_options(igt_d3d12 PRIVATE
        -static-libgcc
        -static-libstdc++
        -Wl,-Bstatic -lstdc++ -lpthread -Wl,-Bdynamic
    )
endif()
