# SPDX-License-Identifier: BSL-1.0

# vspk_router_test(name) builds name.cpp. With SANITIZE, name-suffix is a second build of the test
# and of the library's sources; these run one at a time, to keep the load low.
get_target_property(router_sources vspk-router-core SOURCES)
list(TRANSFORM router_sources PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/../")

function(vspk_router_test name)
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "SUFFIX;SANITIZE" "")
  set(target ${name})
  if(arg_SANITIZE)
    set(target ${name}-${arg_SUFFIX})
  endif()
  add_executable(${target} ${name}.cpp)
  target_include_directories(${target} PRIVATE "${CMAKE_SOURCE_DIR}/protocol/tests")
  if(arg_SANITIZE)
    target_sources(${target} PRIVATE ${router_sources})
    target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../src")
    target_link_libraries(${target} PRIVATE vspk-protocol)
    target_compile_options(${target} PRIVATE -fsanitize=${arg_SANITIZE} -fno-sanitize-recover=all)
    target_link_options(${target} PRIVATE -fsanitize=${arg_SANITIZE})
  else()
    target_link_libraries(${target} PRIVATE vspk-router-core)
  endif()
  add_test(NAME router.${target} COMMAND ${target})
  if(arg_SANITIZE)
    set_tests_properties(router.${target} PROPERTIES RUN_SERIAL TRUE)
  endif()
endfunction()

vspk_router_test(loop_test)
vspk_router_test(spec_control_test)
vspk_router_test(spec_reader_test)
vspk_router_test(threads_test)
vspk_router_test(threads_test SUFFIX tsan SANITIZE thread)
# Nonsense in the shared memory must not cause undefined behavior.
vspk_router_test(spec_reader_test SUFFIX asan
  SANITIZE address,undefined,float-cast-overflow)
