find_package(Qt6 REQUIRED COMPONENTS Core Widgets Concurrent)

add_library(monitor_runtime STATIC
    alarm_dialog.cpp
    alarm_dialog.h
    history_dialog.cpp
    history_dialog.h
    monitor_service.cpp
    monitor_service.h
    trend_chart.cpp
    trend_chart.h
    main_window.cpp
    main_window.h
    data_source.h
    mock_data_source.cpp
    mock_data_source.h
    modbus_data_source.cpp
    modbus_data_source.h
)

target_include_directories(monitor_runtime PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(monitor_runtime
    PUBLIC
        industrial_core
        industrial_acquisition
        industrial_storage
        Qt6::Widgets
    PRIVATE industrial_options Qt6::Concurrent
)

add_executable(monitor main.cpp)
target_link_libraries(monitor PRIVATE monitor_runtime industrial_options)

target_compile_definitions(monitor
    PRIVATE
        INDUSTRIAL_DEFAULT_CONFIG_PATH="${CMAKE_SOURCE_DIR}/configs/demo_single_motor.json"
        INDUSTRIAL_VERSION="${PROJECT_VERSION}"
)
