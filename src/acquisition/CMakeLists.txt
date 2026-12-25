find_package(Qt6 REQUIRED COMPONENTS Core Network SerialBus)

add_library(industrial_acquisition STATIC
    include/industrial/acquisition/telemetry_client.h
    src/telemetry_client.cpp
    include/industrial/acquisition/modbus_device_client.h
    src/modbus_device_client.cpp
)

target_include_directories(industrial_acquisition
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(industrial_acquisition
    PUBLIC
        industrial_core
        Qt6::Core
        Qt6::Network
        Qt6::SerialBus
    PRIVATE
        industrial_options
)
