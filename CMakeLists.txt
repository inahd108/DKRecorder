cmake_minimum_required(VERSION 3.28)

project(DKRecorder VERSION 0.0.1 LANGUAGES CXX)

if(NOT WIN32)
    message(FATAL_ERROR "DKRecorder's engine targets Windows only.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

add_compile_definitions(
    UNICODE _UNICODE
    WIN32_LEAN_AND_MEAN NOMINMAX
    # Minimum OS: Windows 10 2004 (NTDDI_WIN10_VB), the first with per-process audio loopback.
    # Newer APIs are called only after runtime checks.
    _WIN32_WINNT=0x0A00 WINVER=0x0A00 NTDDI_VERSION=0x0A000008
    DK_VERSION_STRING="${PROJECT_VERSION}"
)
add_compile_options(/W4 /permissive- /utf-8 /Zc:__cplusplus /EHsc /diagnostics:caret)

option(DK_BUILD_TESTS "Build engine unit tests" ON)

add_subdirectory(engine)
add_subdirectory(tools/stressgame)

if(DK_BUILD_TESTS)
    enable_testing()
    add_subdirectory(engine/tests)
endif()
