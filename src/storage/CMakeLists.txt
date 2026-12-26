find_package(Qt6 REQUIRED COMPONENTS Core Sql)
find_package(Threads REQUIRED)

add_library(industrial_storage STATIC
    src/alarm_store.cpp
    src/chunk_codec.cpp
    src/chunk_directory.cpp
    src/chunk_store.cpp
    src/sqlite_store.cpp
    src/storage_writer.cpp
)
target_include_directories(industrial_storage PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(industrial_storage
    PUBLIC industrial_core industrial_alarms
    PRIVATE Qt6::Sql Threads::Threads industrial_options
)
