# The game client: one Vulkan layer for every platform plus, on Windows, drop-in proxy DLLs
# (vulkan-1.dll for Vulkan/DXVK games, d3d9/d3d10/d3d11/d3d12.dll for native Direct3D games).

#   hooks/<api>.cpp       where frames are intercepted (Vulkan layer entry points, D3D9, DXGI)
#   renderers/<api>.cpp   overlay drawing + frame capture per graphics API
#   proxies/<dll>.cpp     drop-in DLL entry points; proxies/exports/ lists what they forward
#   manifests/            Vulkan layer manifests

include_directories(${CMAKE_CURRENT_SOURCE_DIR})

# Default overlay settings, next to the built client libraries.
configure_file(igt_overlay.ini igt_overlay.ini COPYONLY)

# ------------------------------------------------------------------------------- Vulkan layer
add_library(igt_imgui_vulkan STATIC ../third_party/imgui/backends/imgui_impl_vulkan.cpp)
target_link_libraries(igt_imgui_vulkan PUBLIC igt_imgui igt_vulkan_headers)
target_compile_definitions(igt_imgui_vulkan PUBLIC IMGUI_IMPL_VULKAN_NO_PROTOTYPES)
target_compile_options(igt_imgui_vulkan PRIVATE $<IF:$<CXX_COMPILER_ID:MSVC>,/w,-w>)

add_library(igt_layer SHARED hooks/vulkan.cpp renderers/vulkan.cpp)
target_link_libraries(igt_layer PRIVATE igt_core igt_imgui_vulkan)
igt_warnings(igt_layer)

if(WIN32)
    target_sources(igt_layer PRIVATE manifests/windows.def)
    set_target_properties(igt_layer PROPERTIES PREFIX "")
    configure_file(manifests/windows.json igt_layer.json COPYONLY)
else()
    target_link_options(igt_layer PRIVATE -Wl,--no-undefined -Wl,--exclude-libs,ALL)
    # Manifest for running from the build tree; install_layer.sh rewrites the library path.
    set(IGT_LAYER_LIBRARY_PATH "$<TARGET_FILE:igt_layer>")
    configure_file(manifests/linux.json.in igt_layer.json.in @ONLY)
    file(GENERATE OUTPUT igt_layer.json INPUT ${CMAKE_CURRENT_BINARY_DIR}/igt_layer.json.in)
endif()

# ------------------------------------------------------------------------ Windows proxy DLLs
if(WIN32)
    # vulkan-1.dll: loads the layer from its own folder, for Vulkan / DXVK / VKD3D-Proton games.
    add_library(vulkan_proxy SHARED proxies/vulkan.cpp)
    igt_forward_exports(vulkan_proxy vulkan-1 ${CMAKE_CURRENT_SOURCE_DIR}/proxies/exports/vulkan-1.txt)
    set_target_properties(vulkan_proxy PROPERTIES OUTPUT_NAME vulkan-1 PREFIX "")
    igt_warnings(vulkan_proxy)

    # d3d9.dll, d3d10.dll, d3d11.dll and d3d12.dll: one code base, four export tables.
    add_library(igt_imgui_dx STATIC
        ../third_party/imgui/backends/imgui_impl_dx9.cpp
        ../third_party/imgui/backends/imgui_impl_dx10.cpp
        ../third_party/imgui/backends/imgui_impl_dx11.cpp
        ../third_party/imgui/backends/imgui_impl_dx12.cpp
    )
    target_link_libraries(igt_imgui_dx PUBLIC igt_imgui d3dcompiler dxguid)
    target_compile_options(igt_imgui_dx PRIVATE /w)

    add_library(igt_d3d OBJECT
        proxies/d3d.cpp
        hooks/d3d9.cpp
        hooks/dxgi.cpp
        renderers/d3d9.cpp
        renderers/d3d11.cpp
        renderers/d3d12.cpp
    )
    target_link_libraries(igt_d3d PUBLIC igt_core igt_imgui_dx igt_minhook)
    igt_warnings(igt_d3d)

    # The system DLLs are never linked: they are loaded from System32 at run time, because an
    # import of e.g. d3d11.dll would resolve to the proxy itself.
    foreach(api d3d9 d3d10 d3d11 d3d12)
        add_library(${api} SHARED)
        igt_forward_exports(${api} ${api} ${CMAKE_CURRENT_SOURCE_DIR}/proxies/exports/${api}.txt)
        target_link_libraries(${api} PRIVATE igt_d3d)
        set_target_properties(${api} PROPERTIES PREFIX "")
    endforeach()
endif()

# -------------------------------------------------------------------------- test applications
if(IGT_BUILD_TESTS AND WIN32)
    # ".lib" spelled out: plain d3d9..d3d12 are the proxy targets of this project.
    add_executable(test_dx_app tests/test_dx_app.cpp)
    target_link_libraries(test_dx_app PRIVATE d3d9.lib d3d10.lib d3d11.lib d3d12.lib dxgi.lib)
    igt_warnings(test_dx_app)
elseif(IGT_BUILD_TESTS)
    find_package(Vulkan QUIET)
    find_package(X11 QUIET)
    if(Vulkan_FOUND AND X11_FOUND)
        add_library(igt_test_font STATIC tests/support/font_atlas.cpp)
        target_include_directories(igt_test_font PUBLIC tests/support)
        target_link_libraries(igt_test_font PUBLIC igt_core)
        target_compile_options(igt_test_font PRIVATE -w)

        foreach(app test_vk_app mini_game_demo)
            add_executable(${app} tests/${app}.cpp)
            target_compile_definitions(${app} PRIVATE VK_USE_PLATFORM_XLIB_KHR)
            target_link_libraries(${app} PRIVATE igt_test_font Vulkan::Vulkan X11::X11)
        endforeach()
    else()
        message(STATUS "Vulkan loader or X11 not found: skipping the Vulkan test applications")
    endif()
endif()
