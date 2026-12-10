add_library(logging logging.cpp)
target_include_directories(logging PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(logging PUBLIC stm32cubemx utility)

if(ZENITH_DEBUG_USART1)
    target_compile_definitions(logging PUBLIC ZENITH_DEBUG_UART=huart1)
else()
    target_compile_definitions(logging PUBLIC ZENITH_DEBUG_UART=huart10)
endif()

set(ROTATE_LOG_BUFFER ON)

if(ROTATE_LOG_BUFFER)
    target_compile_definitions(logging PUBLIC ROTATE_LOG_BUFFER)
endif()
