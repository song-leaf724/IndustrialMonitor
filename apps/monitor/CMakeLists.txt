find_package(Qt6 REQUIRED COMPONENTS Core Widgets)

add_executable(monitor
    main.cpp
    main_window.cpp
    main_window.h
    data_source.h
    mock_data_source.cpp
    mock_data_source.h
    modbus_data_source.cpp
    modbus_data_source.h
)

target_link_libraries(monitor
    PRIVATE
        industrial_core
        industrial_acquisition
        Qt6::Widgets
        industrial_options
)

target_compile_definitions(monitor
    PRIVATE
        INDUSTRIAL_DEFAULT_CONFIG_PATH="${CMAKE_SOURCE_DIR}/configs/demo_single_motor.json"
)
