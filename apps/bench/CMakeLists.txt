find_package(Qt6 REQUIRED COMPONENTS Core Sql)

add_library(bench_runtime STATIC workload.cpp runner.cpp)
target_include_directories(bench_runtime PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(bench_runtime PUBLIC industrial_storage PRIVATE industrial_options Qt6::Core)

add_executable(bench main.cpp)
target_link_libraries(bench PRIVATE bench_runtime industrial_options Qt6::Core Qt6::Sql)
target_compile_definitions(bench PRIVATE
    BENCH_CONFIG="$<CONFIG>"
    BENCH_COMPILER="${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}"
)
if(WIN32)
    target_link_libraries(bench PRIVATE psapi)
endif()

add_executable(chunk_check chunk_check.cpp)
target_link_libraries(chunk_check PRIVATE bench_runtime industrial_options Qt6::Core)

add_executable(queue_latency queue_latency.cpp)
target_link_libraries(queue_latency PRIVATE bench_runtime industrial_options Qt6::Core)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(chunk_crash_check chunk_crash_check.cpp)
    target_link_libraries(chunk_crash_check PRIVATE bench_runtime industrial_options Qt6::Core)
endif()
