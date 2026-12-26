add_library(zenith_roll roll.cpp)
target_include_directories(zenith_roll PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(zenith_roll PUBLIC zenith_motor zenith_state zenith_chassis_cmd)
