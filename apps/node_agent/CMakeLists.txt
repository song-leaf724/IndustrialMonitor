cmake_minimum_required(VERSION 3.22)

if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(NodeAgent LANGUAGES CXX)
    include(CTest)
endif()

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
        message(FATAL_ERROR "node_agent requires Linux")
    endif()
    return()
endif()

add_executable(node_agent main.cpp telemetry.cpp)
set_target_properties(node_agent PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    AUTOMOC OFF
    AUTORCC OFF
    AUTOUIC OFF
)

if(TARGET industrial_options)
    target_link_libraries(node_agent PRIVATE industrial_options)
else()
    target_compile_options(node_agent PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(NOT DEFINED BUILD_TESTING OR BUILD_TESTING)
    find_package(Python3 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME node_agent_loopback
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/loopback_test.py $<TARGET_FILE:node_agent>)
        set_tests_properties(node_agent_loopback PROPERTIES TIMEOUT 20)
    endif()
endif()
