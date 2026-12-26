# SPDX-License-Identifier: BSL-1.0
include(CheckCXXCompilerFlag)

# The parts of the router that need no hardware: no Core Audio, and time is passed in.
add_library(vspk-router-core STATIC
  src/clock_control.cpp
  src/downmix.cpp
  src/latency_controller.cpp
  src/output_line.cpp
  src/output_stage.cpp
  src/rate_estimator.cpp
  src/renderer.cpp
  src/ring_reader.cpp)
target_include_directories(vspk-router-core PUBLIC src)
target_link_libraries(vspk-router-core PUBLIC vspk-protocol)

# Lets the compiler check what is marked VSPK_REALTIME.
check_cxx_compiler_flag(-Wfunction-effects VSPK_HAS_FUNCTION_EFFECTS)
if(VSPK_HAS_FUNCTION_EFFECTS)
  target_compile_options(vspk-router-core PUBLIC -Wfunction-effects)
endif()

add_subdirectory(tests)
