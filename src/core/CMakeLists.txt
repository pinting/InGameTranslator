cmake_minimum_required(VERSION 3.16)
project(InGameTranslatorCore VERSION 2.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT TARGET igt_core)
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
endif()
