cmake_minimum_required(VERSION 3.22)
project(IndustrialMonitor VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

option(INDUSTRIAL_ENABLE_ASAN "Enable AddressSanitizer and UndefinedBehaviorSanitizer (GCC/Clang)" OFF)

add_library(industrial_options INTERFACE)
if(MSVC)
    target_compile_options(industrial_options INTERFACE /utf-8 /W4 /permissive-)
else()
    target_compile_options(industrial_options INTERFACE -Wall -Wextra -Wpedantic)
    if(INDUSTRIAL_ENABLE_ASAN)
        target_compile_options(industrial_options INTERFACE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(industrial_options INTERFACE -fsanitize=address,undefined)
    endif()
endif()

enable_testing()

add_subdirectory(src/core)
add_subdirectory(src/acquisition)
add_subdirectory(apps/simulator)
add_subdirectory(apps/monitor)
add_subdirectory(tests)
