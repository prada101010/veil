cmake_minimum_required(VERSION 3.22)
project(veil LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

set(ESP_CORE_SOURCES
    src/core/mem.cpp
    src/core/arm64.cpp
    src/core/anticheat.cpp
    src/core/transform.cpp
    src/core/esp.cpp
    src/core/game.cpp
    src/core/aim.cpp
)

if(NOT ANDROID)
    enable_testing()
    add_executable(veil_tests tests/test_core.cpp ${ESP_CORE_SOURCES})
    target_include_directories(veil_tests PRIVATE src)
    target_compile_options(veil_tests PRIVATE -O2 -Wall -Wextra)
    add_test(NAME veil_tests COMMAND veil_tests)
    return()
endif()

add_executable(veil
    src/main.cpp
    src/platform/overlay.cpp
    src/platform/input.cpp
    ${ESP_CORE_SOURCES}
    third_party/imgui/imgui.cpp
    third_party/imgui/imgui_draw.cpp
    third_party/imgui/imgui_tables.cpp
    third_party/imgui/imgui_widgets.cpp
    third_party/imgui/backends/imgui_impl_opengl3.cpp
)

target_include_directories(veil PRIVATE
    src
    third_party/imgui
    third_party/imgui/backends
    third_party/android_native_surface
)

target_compile_definitions(veil PRIVATE
    IMGUI_IMPL_OPENGL_ES3
    IMGUI_DEFINE_MATH_OPERATORS
    SURFACE_LOG_ENABLE=0
)

target_compile_options(veil PRIVATE
    -O2
    -fexceptions
    -Wno-unused-parameter
    -Wno-missing-field-initializers
    -Wno-format-security
)

target_link_libraries(veil PRIVATE
    android
    log
    EGL
    GLESv3
    dl
    m
)

target_link_options(veil PRIVATE
    -fPIE
    -pie
    -Wl,--gc-sections
    -Wl,--exclude-libs,ALL
    -s
)
