cmake_minimum_required(VERSION 3.16)
project(InGameTranslatorClient VERSION 2.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(IGT_BUILD_TESTS "Build unit tests and Vulkan end-to-end test app" ON)

find_package(Python3 REQUIRED COMPONENTS Interpreter)

find_path(VULKAN_INCLUDE_DIR
    NAMES vulkan/vulkan.h
    HINTS
        "$ENV{VULKAN_SDK}/Include"
        "$ENV{VULKAN_SDK}/include"
        /usr/include
)
if(NOT VULKAN_INCLUDE_DIR)
    message(FATAL_ERROR "Could not find vulkan/vulkan.h. Install libvulkan-dev or the Vulkan SDK.")
endif()
if(MINGW AND VULKAN_INCLUDE_DIR STREQUAL "/usr/include")
    set(_MINGW_VK_HEADERS "${CMAKE_CURRENT_BINARY_DIR}/vk-headers")
    file(MAKE_DIRECTORY "${_MINGW_VK_HEADERS}")
    if(NOT EXISTS "${_MINGW_VK_HEADERS}/vulkan")
        file(CREATE_LINK "/usr/include/vulkan" "${_MINGW_VK_HEADERS}/vulkan" SYMBOLIC)
    endif()
    if(EXISTS "/usr/include/vk_video" AND NOT EXISTS "${_MINGW_VK_HEADERS}/vk_video")
        file(CREATE_LINK "/usr/include/vk_video" "${_MINGW_VK_HEADERS}/vk_video" SYMBOLIC)
    endif()
    set(VULKAN_INCLUDE_DIR "${_MINGW_VK_HEADERS}" CACHE PATH "Isolated Vulkan headers for MinGW" FORCE)
endif()

find_program(GLSLC_EXECUTABLE NAMES glslc HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin")
find_program(GLSLANG_EXECUTABLE NAMES glslangValidator HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin")

set(GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${GENERATED_DIR}")

set(VERT_GLSL "${CMAKE_CURRENT_SOURCE_DIR}/shaders/overlay.vert")
set(FRAG_GLSL "${CMAKE_CURRENT_SOURCE_DIR}/shaders/overlay.frag")
set(VERT_SPV "${GENERATED_DIR}/overlay_vert.spv")
set(FRAG_SPV "${GENERATED_DIR}/overlay_frag.spv")
set(SHADERS_HEADER "${GENERATED_DIR}/overlay_shaders.h")

if(GLSLC_EXECUTABLE)
    add_custom_command(
        OUTPUT "${VERT_SPV}"
        COMMAND "${GLSLC_EXECUTABLE}" -O "${VERT_GLSL}" -o "${VERT_SPV}"
        DEPENDS "${VERT_GLSL}"
        COMMENT "Compiling overlay.vert -> SPIR-V (glslc)"
    )
    add_custom_command(
        OUTPUT "${FRAG_SPV}"
        COMMAND "${GLSLC_EXECUTABLE}" -O "${FRAG_GLSL}" -o "${FRAG_SPV}"
        DEPENDS "${FRAG_GLSL}"
        COMMENT "Compiling overlay.frag -> SPIR-V (glslc)"
    )
elseif(GLSLANG_EXECUTABLE)
    add_custom_command(
        OUTPUT "${VERT_SPV}"
        COMMAND "${GLSLANG_EXECUTABLE}" -V "${VERT_GLSL}" -o "${VERT_SPV}"
        DEPENDS "${VERT_GLSL}"
        COMMENT "Compiling overlay.vert -> SPIR-V (glslangValidator)"
    )
    add_custom_command(
        OUTPUT "${FRAG_SPV}"
        COMMAND "${GLSLANG_EXECUTABLE}" -V "${FRAG_GLSL}" -o "${FRAG_SPV}"
        DEPENDS "${FRAG_GLSL}"
        COMMENT "Compiling overlay.frag -> SPIR-V (glslangValidator)"
    )
else()
    message(FATAL_ERROR "Neither glslc nor glslangValidator found. Install glslc or glslang-tools.")
endif()

add_custom_command(
    OUTPUT "${SHADERS_HEADER}"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/spv_to_header.py"
            "${VERT_SPV}" "${FRAG_SPV}" "${SHADERS_HEADER}"
    DEPENDS "${VERT_SPV}" "${FRAG_SPV}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/spv_to_header.py"
    COMMENT "Embedding SPIR-V shaders into overlay_shaders.h"
)

add_custom_target(igt_shaders DEPENDS "${SHADERS_HEADER}")

# Vendored Dear ImGui + Vulkan backend (compiled with NO_PROTOTYPES and hidden visibility)
add_library(igt_imgui STATIC
    third_party/imgui/imgui.cpp
    third_party/imgui/imgui_draw.cpp
    third_party/imgui/imgui_tables.cpp
    third_party/imgui/imgui_widgets.cpp
    third_party/imgui/backends/imgui_impl_vulkan.cpp
)
set_target_properties(igt_imgui PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)
target_include_directories(igt_imgui PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui"
    "${VULKAN_INCLUDE_DIR}"
)
target_compile_definitions(igt_imgui PUBLIC
    IMGUI_IMPL_VULKAN_NO_PROTOTYPES
    VK_NO_PROTOTYPES
)
if(MSVC)
    target_compile_options(igt_imgui PRIVATE /w)
else()
    target_compile_options(igt_imgui PRIVATE -w)
endif()

# Reusable static core library
add_library(igt_core STATIC
    src/config.cpp
    src/logger.cpp
    src/image_encoder.cpp
    src/font_atlas.cpp
    src/http_client.cpp
    src/translate_client.cpp
    src/input.cpp
)

set_target_properties(igt_core PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)
target_include_directories(igt_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party"
)

if(WIN32)
    target_link_libraries(igt_core PUBLIC winhttp)
else()
    target_link_libraries(igt_core PUBLIC pthread dl)
endif()

# Vulkan Layer shared library
set(LAYER_SOURCES
    src/imgui_overlay.cpp
    src/overlay_renderer.cpp
    src/layer_entry.cpp
    "${SHADERS_HEADER}"
)

if(WIN32)
    list(APPEND LAYER_SOURCES manifests/VkLayer_ingame_translator.def)
endif()

add_library(VkLayer_ingame_translator SHARED ${LAYER_SOURCES})
add_dependencies(VkLayer_ingame_translator igt_shaders)

target_include_directories(VkLayer_ingame_translator PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party"
    "${GENERATED_DIR}"
    "${VULKAN_INCLUDE_DIR}"
)

target_link_libraries(VkLayer_ingame_translator PRIVATE igt_core igt_imgui)

if(WIN32)
    set_target_properties(VkLayer_ingame_translator PROPERTIES
        PREFIX ""
        OUTPUT_NAME "VkLayer_ingame_translator"
    )
    if(MINGW)
        target_link_options(VkLayer_ingame_translator PRIVATE -static -static-libgcc -static-libstdc++)
    endif()
    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/manifests/VkLayer_ingame_translator_win.json.in"
        "${CMAKE_CURRENT_BINARY_DIR}/VkLayer_ingame_translator.json"
        @ONLY
    )
else()
    set_target_properties(VkLayer_ingame_translator PROPERTIES
        PREFIX "lib"
        OUTPUT_NAME "VkLayer_ingame_translator"
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON
    )
    set(IGT_LAYER_LIBRARY_PATH "${CMAKE_CURRENT_BINARY_DIR}/libVkLayer_ingame_translator.so")
    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/manifests/VkLayer_ingame_translator.json.in"
        "${CMAKE_CURRENT_BINARY_DIR}/VkLayer_ingame_translator.json"
        @ONLY
    )
endif()

if(MSVC)
    target_compile_options(igt_core PRIVATE /W4)
    target_compile_options(VkLayer_ingame_translator PRIVATE /W4)
else()
    target_compile_options(igt_core PRIVATE -Wall -Wextra -Wno-unused-parameter)
    target_compile_options(VkLayer_ingame_translator PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()

if(IGT_BUILD_TESTS AND NOT WIN32)
    enable_testing()

    add_executable(test_unit tests/test_unit.cpp)
    target_link_libraries(test_unit PRIVATE igt_core)
    add_test(NAME unit_tests COMMAND test_unit)

    find_library(VULKAN_LIBRARY NAMES vulkan)
    find_library(X11_LIBRARY NAMES X11)
    if(VULKAN_LIBRARY AND X11_LIBRARY)
        add_executable(test_vk_app tests/test_vk_app.cpp)
        target_include_directories(test_vk_app PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/include"
            "${CMAKE_CURRENT_SOURCE_DIR}/third_party"
            "${VULKAN_INCLUDE_DIR}"
        )
        target_compile_definitions(test_vk_app PRIVATE VK_USE_PLATFORM_XLIB_KHR)
        target_link_libraries(test_vk_app PRIVATE igt_core "${VULKAN_LIBRARY}" "${X11_LIBRARY}")

        add_executable(mini_game_demo tests/mini_game_demo.cpp)
        target_include_directories(mini_game_demo PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/include"
            "${CMAKE_CURRENT_SOURCE_DIR}/third_party"
            "${VULKAN_INCLUDE_DIR}"
        )
        target_compile_definitions(mini_game_demo PRIVATE VK_USE_PLATFORM_XLIB_KHR)
        target_link_libraries(mini_game_demo PRIVATE igt_core "${VULKAN_LIBRARY}" "${X11_LIBRARY}")
    endif()
endif()
