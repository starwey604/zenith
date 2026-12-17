add_library(zenith_algo STATIC MecanumSolver.cpp casadi_zenith_arm.c)
target_include_directories(zenith_algo PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
# MecanumSolver itself is dependency free; the rest of the headers in this
# directory (Mahony, LinearESO3rd, FrictionCompensator) still pull these in.
target_link_libraries(zenith_algo PUBLIC gcem stm32cubemx)
set_source_files_properties(casadi_zenith_arm.c PROPERTIES
    COMPILE_OPTIONS "-fsingle-precision-constant;-Wno-unused-parameter;-Wno-unused-variable"
)
