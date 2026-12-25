add_library(industrial_alarms STATIC src/alarm_engine.cpp)
target_include_directories(industrial_alarms PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(industrial_alarms PRIVATE industrial_options)
set_target_properties(industrial_alarms PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
