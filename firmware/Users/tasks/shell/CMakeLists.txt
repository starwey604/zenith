add_library(zenith_shell_task shell_task.cpp cmds_arm.cpp)
target_include_directories(zenith_shell_task PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(zenith_shell_task PUBLIC
        stm32cubemx windshell::windshell flashdb zenith_cmd flash logging zenith_motor zenith_power zenith_state zenith_algo zenith_arm_task
)
