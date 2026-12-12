# InGameTranslator native clients.
#   Linux   : Vulkan layer (+ tests)
#   Windows : Vulkan layer + vulkan-1.dll drop-in proxy + d3d9/d3d10/d3d11/d3d12 drop-in proxies
cmake_minimum_required(VERSION 3.20)
project(InGameTranslator VERSION 3.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)
# Static CRT: the drop-in DLLs must not depend on a Visual C++ redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

option(IGT_BUILD_TESTS "Build unit tests and the Vulkan test applications" ON)

list(APPEND CMAKE_MODULE_PATH ${CMAKE_CURRENT_SOURCE_DIR}/cmake)
include(ForwardExports)

if(MSVC)
    add_compile_options(/utf-8)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

# Warning flags for first-party targets.
function(igt_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /wd4100 /wd4324)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)
    endif()
endfunction()

if(IGT_BUILD_TESTS AND NOT WIN32)
    enable_testing()
endif()

add_subdirectory(src/third_party)
add_subdirectory(src/core)
add_subdirectory(src/client)
