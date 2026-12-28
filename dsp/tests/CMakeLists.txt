# SPDX-License-Identifier: BSL-1.0

# vspk_dsp_test(name [LIBRARIES library...]) builds name.cpp twice: as shipped, and as name-asan with
# the sources of those of our libraries that it uses.
function(vspk_dsp_test name)
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "" "LIBRARIES;ARGUMENTS")
  if(NOT arg_LIBRARIES)
    set(arg_LIBRARIES vspk-dsp)
  endif()
  foreach(suffix IN ITEMS "" "-asan")
    set(target ${name}${suffix})
    add_executable(${target} ${name}.cpp)
    target_include_directories(${target} PRIVATE "${CMAKE_SOURCE_DIR}/protocol/tests")
    target_link_libraries(${target} PRIVATE ${arg_LIBRARIES})
    if(suffix)
      foreach(library IN LISTS arg_LIBRARIES)
        get_target_property(sources ${library} SOURCES)
        get_target_property(directory ${library} SOURCE_DIR)
        list(TRANSFORM sources PREPEND "${directory}/")
        target_sources(${target} PRIVATE ${sources})
      endforeach()
      target_compile_options(${target} PRIVATE -fsanitize=address,undefined,float-cast-overflow
        -fno-sanitize-recover=all)
      target_link_options(${target} PRIVATE -fsanitize=address,undefined)
    endif()
    add_test(NAME dsp.${target} COMMAND ${target} ${arg_ARGUMENTS})
    set_tests_properties(dsp.${target} PROPERTIES TIMEOUT 120)
  endforeach()
endfunction()

vspk_dsp_test(convolver_test)

# Not a test: measures the time of render callbacks (docs/FINDINGS.md).
add_executable(vspk-convolver-bench convolver_bench.cpp)
target_link_libraries(vspk-convolver-bench PRIVATE vspk-dsp)
