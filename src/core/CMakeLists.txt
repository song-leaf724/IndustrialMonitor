find_package(Qt6 REQUIRED COMPONENTS Core)

add_library(industrial_core STATIC
    src/config_loader.cpp
    src/register_decoder.cpp
)

target_include_directories(industrial_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(industrial_core
    PUBLIC
        Qt6::Core
    PRIVATE
        industrial_options
)
