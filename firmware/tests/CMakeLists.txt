cmake_minimum_required(VERSION 3.22)
project(zenith_sc3_tests LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(sc3_power_limiter
    sc3_power_limiter.cpp
    ../Users/algo/ChassisPowerLimiter.cpp
)
target_include_directories(sc3_power_limiter PRIVATE ../Users/algo)

if (MSVC)
    target_compile_options(sc3_power_limiter PRIVATE /W4 /WX)
else()
    target_compile_options(sc3_power_limiter PRIVATE -Wall -Wextra -Werror)
endif()

enable_testing()
add_executable(protected_drive protected_drive.cpp ../Users/algo/ChassisPowerLimiter.cpp)
target_include_directories(protected_drive PRIVATE ../Users/tasks/chassis ../Users/modules/chassis ../Users/algo)
add_test(NAME protected_drive COMMAND protected_drive)
add_executable(buzzer_melody buzzer_melody.cpp)
add_test(NAME buzzer_melody COMMAND buzzer_melody)
add_test(NAME sc3_power_limiter COMMAND sc3_power_limiter)

add_executable(island_rx island_rx.cpp)
target_include_directories(island_rx PRIVATE ../Users/modules/island ../Users/modules/motor)
add_test(NAME island_rx COMMAND island_rx)

add_executable(island_sim island_sim.cpp)
target_include_directories(island_sim PRIVATE ../Users/modules/island ../Users/modules/motor)
add_test(NAME island_sim COMMAND island_sim)

add_executable(island_control island_control.cpp)
target_include_directories(island_control PRIVATE ../Users/modules/island ../Users/modules/motor)
target_include_directories(island_control PRIVATE ../Users/tasks/chassis ../Users/modules/chassis ../Users/modules/ui ../Users/algo)
foreach(stage P2 P3 P4 P5 remote keyboard drive interlock)
    add_test(NAME island_${stage} COMMAND island_control ${stage})
endforeach()

add_executable(supercap_gears supercap_gears.cpp
    ../Users/algo/ChassisPowerLimiter.cpp
    ../Users/modules/supercap/supercap.cpp
    ../Users/modules/supercap/supercap_safety.cpp
    ../Users/modules/power/power_outer.cpp)
target_include_directories(supercap_gears PRIVATE supercap_host ../Users/algo ../Users/modules/supercap
    ../Users/modules/power ../Users/state ../Users/utility ../Users/modules/ui)
add_test(NAME supercap_gears COMMAND supercap_gears)

add_executable(roll_control roll_control.cpp ../Users/modules/roll/roll.cpp)
target_include_directories(roll_control PRIVATE roll_host supercap_host
    ../Users/modules/roll ../Users/modules/chassis ../Users/state ../Users/utility ../Users/modules/motor)
add_test(NAME roll_control COMMAND roll_control)
