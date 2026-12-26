find_package(Qt6 REQUIRED COMPONENTS Concurrent Core Network SerialBus Sql Test)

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

add_executable(telemetry_tests telemetry_tests.cpp)
target_link_libraries(telemetry_tests PRIVATE industrial_acquisition Qt6::Test industrial_options)
add_test(NAME telemetry_tests COMMAND telemetry_tests)

add_executable(bench_tests bench_tests.cpp)
target_link_libraries(bench_tests PRIVATE bench_runtime Qt6::Test industrial_options)
add_test(NAME bench_tests COMMAND bench_tests)
add_test(NAME bench_invalid COMMAND bench --batch 0 --output invalid)
set_tests_properties(bench_invalid PROPERTIES WILL_FAIL TRUE)

add_executable(chunk_store_tests chunk_store_tests.cpp)
target_link_libraries(chunk_store_tests PRIVATE bench_runtime Qt6::Test industrial_options)
add_test(NAME chunk_store_tests COMMAND chunk_store_tests)

add_executable(chunk_codec_tests chunk_codec_tests.cpp)
target_include_directories(chunk_codec_tests PRIVATE ${PROJECT_SOURCE_DIR}/src/storage/src)
target_link_libraries(chunk_codec_tests PRIVATE industrial_storage Qt6::Test industrial_options)
add_test(NAME chunk_codec_tests COMMAND chunk_codec_tests)
add_test(NAME chunk_roundtrip COMMAND chunk_check --samples 65537 --block 1024)

add_executable(storage_tests storage_tests.cpp)
target_link_libraries(storage_tests PRIVATE bench_runtime Qt6::Test industrial_options)
add_test(NAME storage_tests COMMAND storage_tests)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_test(NAME chunk_crash_check COMMAND chunk_crash_check)
    set_tests_properties(chunk_crash_check PROPERTIES TIMEOUT 45)
endif()

add_executable(monitor_tests monitor_tests.cpp)
target_link_libraries(monitor_tests PRIVATE monitor_runtime Qt6::Test industrial_options)
if(WIN32)
    target_link_libraries(monitor_tests PRIVATE psapi)
endif()
target_compile_definitions(monitor_tests PRIVATE MIXED_CONFIG_PATH="${CMAKE_SOURCE_DIR}/configs/demo_mixed.json")
add_test(NAME monitor_tests COMMAND monitor_tests)
set_tests_properties(monitor_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(alarm_engine_tests alarm_engine_tests.cpp)
target_link_libraries(alarm_engine_tests PRIVATE industrial_alarms Qt6::Test industrial_options)
add_test(NAME alarm_engine_tests COMMAND alarm_engine_tests)

add_executable(history_tests history_tests.cpp)
target_link_libraries(history_tests PRIVATE monitor_runtime Qt6::Concurrent Qt6::Sql Qt6::Test industrial_options)
add_test(NAME history_tests COMMAND history_tests)
set_tests_properties(history_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

foreach(test_name IN ITEMS sqlite_store_tests storage_writer_tests alarm_store_tests)
    add_executable(${test_name} ${test_name}.cpp)
    target_link_libraries(${test_name} PRIVATE industrial_storage Qt6::Sql Qt6::Test industrial_options)
    add_test(NAME ${test_name} COMMAND ${test_name})
endforeach()
