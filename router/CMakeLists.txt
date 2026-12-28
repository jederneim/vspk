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
target_compile_options(vspk-router-core PRIVATE ${VSPK_LIBRARY_OPTIONS})
target_include_directories(vspk-router-core PUBLIC src)
target_link_libraries(vspk-router-core PUBLIC vspk-protocol)

# Lets the compiler check what is marked VSPK_REALTIME.
check_cxx_compiler_flag(-Wfunction-effects VSPK_HAS_FUNCTION_EFFECTS)
if(VSPK_HAS_FUNCTION_EFFECTS)
  target_compile_options(vspk-router-core PUBLIC -Wfunction-effects)
endif()

# The whole library. One archive holds everything, for users without CMake; include/ has its C API
# and the module map for Swift.
add_library(vspk-router STATIC
  src/api.cpp
  src/apps.mm
  src/broker_link.cpp
  src/core_audio.cpp
  src/monitor.cpp
  src/offset_file.cpp
  src/power.cpp
  src/router.cpp
  "${CMAKE_SOURCE_DIR}/common/plist_file.cpp"
  $<TARGET_OBJECTS:vspk-router-core>)
target_compile_options(vspk-router PRIVATE ${VSPK_LIBRARY_OPTIONS})
set_source_files_properties(src/apps.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
set_target_properties(vspk-router PROPERTIES OUTPUT_NAME vspkrouter)
target_include_directories(vspk-router PUBLIC include PRIVATE src "${CMAKE_SOURCE_DIR}/common")
target_link_libraries(vspk-router PRIVATE vspk-protocol PUBLIC
  "-framework AppKit" "-framework AudioToolbox" "-framework CoreAudio" "-framework CoreFoundation" "-framework IOKit")
if(VSPK_HAS_FUNCTION_EFFECTS)
  target_compile_options(vspk-router PRIVATE -Wfunction-effects)
endif()

add_subdirectory(tests)
