find_package(Qt6 REQUIRED COMPONENTS Core Network SerialBus Sql Test)

add_executable(core_tests
    core_tests.cpp
)

target_link_libraries(core_tests
    PRIVATE
        industrial_core
        Qt6::Core
        Qt6::Network
        Qt6::SerialBus
        Qt6::Sql
        Qt6::Test
        industrial_options
)

target_compile_definitions(core_tests
    PRIVATE
        INDUSTRIAL_DEMO_CONFIG_PATH="${CMAKE_SOURCE_DIR}/configs/demo_single_motor.json"
)

add_test(NAME core_tests COMMAND core_tests)

add_executable(modbus_tests
    modbus_loopback_tests.cpp
)

target_link_libraries(modbus_tests
    PRIVATE
        industrial_core
        industrial_acquisition
        Qt6::Core
        Qt6::Network
        Qt6::SerialBus
        Qt6::Test
        industrial_options
)

add_test(NAME modbus_tests COMMAND modbus_tests)
