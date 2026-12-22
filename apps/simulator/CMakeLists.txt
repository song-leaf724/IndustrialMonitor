find_package(Qt6 REQUIRED COMPONENTS Core Network SerialBus)

add_executable(simulator
    main.cpp
    modbus_motor_server.h
    modbus_motor_server.cpp
)

target_link_libraries(simulator
    PRIVATE
        industrial_core
        Qt6::Core
        Qt6::Network
        Qt6::SerialBus
        industrial_options
)

target_compile_definitions(simulator
    PRIVATE
        INDUSTRIAL_DEFAULT_CONFIG_PATH="${CMAKE_SOURCE_DIR}/configs/demo_single_motor.json"
)
