# Vendored dependencies (compiled without warnings).

add_library(igt_imgui STATIC
    imgui/imgui.cpp
    imgui/imgui_draw.cpp
    imgui/imgui_tables.cpp
    imgui/imgui_widgets.cpp
)
target_include_directories(igt_imgui SYSTEM PUBLIC imgui imgui/backends)
target_compile_definitions(igt_imgui PUBLIC IMGUI_DISABLE_OBSOLETE_FUNCTIONS)

add_library(igt_vulkan_headers INTERFACE)
target_include_directories(igt_vulkan_headers SYSTEM INTERFACE vulkan/include)
target_compile_definitions(igt_vulkan_headers INTERFACE VK_NO_PROTOTYPES)

set(_third_party_targets igt_imgui)

if(WIN32)
    add_library(igt_minhook STATIC
        minhook/src/buffer.c
        minhook/src/hook.c
        minhook/src/trampoline.c
        $<IF:$<EQUAL:${CMAKE_SIZEOF_VOID_P},8>,minhook/src/hde/hde64.c,minhook/src/hde/hde32.c>
    )
    target_include_directories(igt_minhook SYSTEM PUBLIC minhook/include)
    list(APPEND _third_party_targets igt_minhook)
endif()

foreach(t IN LISTS _third_party_targets)
    target_compile_options(${t} PRIVATE $<IF:$<C_COMPILER_ID:MSVC>,/w,-w>)
endforeach()
