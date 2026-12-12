# Platform-agnostic client core: config, input, HTTP client, frame encoding and the ImGui overlay UI.

add_library(igt_core STATIC
    src/config.cpp
    src/http_client.cpp
    src/image_encoder.cpp
    src/input.cpp
    src/logger.cpp
    src/overlay.cpp
    src/translate_client.cpp
)
target_include_directories(igt_core PUBLIC include)
target_link_libraries(igt_core PUBLIC igt_imgui)
igt_warnings(igt_core)

find_package(Threads REQUIRED)
if(WIN32)
    target_link_libraries(igt_core PUBLIC winhttp Threads::Threads)
else()
    target_link_libraries(igt_core PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
endif()

if(IGT_BUILD_TESTS AND NOT WIN32)
    add_executable(test_core tests/test_core.cpp)
    target_link_libraries(test_core PRIVATE igt_core)
    add_test(NAME core COMMAND test_core)
endif()
