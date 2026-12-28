# SPDX-License-Identifier: BSL-1.0

# Every test runs twice: with the libraries as shipped, and with all of them under sanitizers.
set(sanitizers -fsanitize=address,undefined,float-cast-overflow -fno-sanitize-recover=all)
function(vspk_asan_library library)
  get_target_property(sources ${library} SOURCES)
  get_target_property(directory ${library} SOURCE_DIR)
  list(TRANSFORM sources PREPEND "${directory}/")
  add_library(${library}-asan STATIC ${sources})
  target_include_directories(${library}-asan PUBLIC
    "$<TARGET_PROPERTY:${library},INTERFACE_INCLUDE_DIRECTORIES>")
  target_link_libraries(${library}-asan PUBLIC ${ARGN})
  target_compile_options(${library}-asan PRIVATE ${sanitizers})
  target_link_options(${library}-asan PUBLIC -fsanitize=address,undefined)
endfunction()

vspk_asan_library(vspk-dsp vspk-protocol "-framework Accelerate")
vspk_asan_library(mysofa z)
target_compile_options(mysofa-asan PRIVATE -w)
vspk_asan_library(vspk-sofa vspk-dsp-asan mysofa-asan)

function(vspk_dsp_test name library)
  foreach(suffix IN ITEMS "" "-asan")
    set(target ${name}${suffix})
    add_executable(${target} ${name}.cpp)
    target_include_directories(${target} PRIVATE "${CMAKE_SOURCE_DIR}/protocol/tests")
    target_link_libraries(${target} PRIVATE ${library}${suffix})
    if(suffix)
      target_compile_options(${target} PRIVATE ${sanitizers})
    endif()
    add_test(NAME dsp.${target} COMMAND ${target} ${ARGN})
    set_tests_properties(dsp.${target} PROPERTIES TIMEOUT 360)
  endforeach()
endfunction()

vspk_dsp_test(convolver_test vspk-dsp)
vspk_dsp_test(hrtf_test vspk-dsp)
vspk_dsp_test(ir_builder_test vspk-dsp "${CMAKE_SOURCE_DIR}/dsp/data")
vspk_dsp_test(sofa_test vspk-sofa)

# Not a test: measures the time of render callbacks (docs/FINDINGS.md).
add_executable(vspk-convolver-bench convolver_bench.cpp)
target_link_libraries(vspk-convolver-bench PRIVATE vspk-dsp)

# A file to import for tests/daemon-live.sh.
add_executable(vspk-example-sofa example_sofa.cpp)
