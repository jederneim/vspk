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

function(vspk_router_part_test name)
  add_executable(${name} parts_test.cpp
    "${CMAKE_CURRENT_SOURCE_DIR}/../src/offset_file.cpp" "${CMAKE_SOURCE_DIR}/common/plist_file.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../src/core_audio.cpp")
  target_include_directories(${name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../src"
    "${CMAKE_SOURCE_DIR}/common" "${CMAKE_CURRENT_SOURCE_DIR}/../include" "${CMAKE_SOURCE_DIR}/protocol/tests")
  target_compile_options(${name} PRIVATE ${ARGN})
  target_link_options(${name} PRIVATE ${ARGN})
  target_link_libraries(${name} PRIVATE vspk-protocol "-framework AudioToolbox"
    "-framework CoreAudio" "-framework CoreFoundation" "-framework IOKit")
  add_test(NAME router.${name} COMMAND ${name})
  set_tests_properties(router.${name} PROPERTIES TIMEOUT 60)
endfunction()

# The whole router in a process of its own, against a real broker run as this user, with outputs
# that need no hardware. Also under ThreadSanitizer, with the library's sources compiled in.
set(router_src "${CMAKE_CURRENT_SOURCE_DIR}/../src")
set_source_files_properties("${router_src}/apps.mm" PROPERTIES COMPILE_OPTIONS -fobjc-arc)
# vspk_router_process_test(name source [sanitizer]) only builds it; the tests are added below.
function(vspk_router_process_test name source)
  add_executable(${name} ${source})
  add_dependencies(${name} test_broker test_broker-v2)
  target_include_directories(${name} PRIVATE
    "${router_src}" "${CMAKE_SOURCE_DIR}/protocol/tests")
  target_link_libraries(${name} PRIVATE vspk-protocol)
  if(ARGN)
    target_sources(${name} PRIVATE ${router_sources}
      "${router_src}/api.cpp" "${router_src}/apps.mm" "${router_src}/broker_link.cpp" "${router_src}/core_audio.cpp"
      "${router_src}/monitor.cpp" "${router_src}/offset_file.cpp" "${router_src}/power.cpp"
      "${router_src}/router.cpp" "${CMAKE_SOURCE_DIR}/common/plist_file.cpp")
    target_include_directories(${name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../include"
      "${CMAKE_SOURCE_DIR}/common")
    target_link_libraries(${name} PRIVATE vspk-tsan-map)
    target_compile_options(${name} PRIVATE ${ARGN})
    target_link_options(${name} PRIVATE ${ARGN})
    target_link_libraries(${name} PRIVATE "-framework AppKit" "-framework AudioToolbox" "-framework CoreAudio"
      "-framework CoreFoundation" "-framework IOKit")
  else()
    target_link_libraries(${name} PRIVATE vspk-router)
  endif()
  # The test's router.req asks for this identifier. No hardened runtime: it would refuse the
  # sanitizer's library.
  add_custom_command(TARGET ${name} POST_BUILD
    COMMAND /usr/bin/codesign --force --sign - --timestamp=none
      --identifier "${VSPK_BASE_ID}.test.router" "$<TARGET_FILE:${name}>"
    VERBATIM)
endfunction()

vspk_router_process_test(router_test router_test.cpp)
vspk_router_process_test(router_test-tsan router_test.cpp -fsanitize=thread)
vspk_router_process_test(recovery_test recovery_test.cpp)
vspk_router_process_test(recovery_test-tsan recovery_test.cpp -fsanitize=thread)
vspk_router_process_test(modes_test modes_test.cpp)
vspk_router_process_test(modes_test-tsan modes_test.cpp -fsanitize=thread)
vspk_router_process_test(change_test change_test.cpp)
vspk_router_process_test(change_test-tsan change_test.cpp -fsanitize=thread)
# keep_output.sh: a failure under load may not come again.
set(keep "${CMAKE_SOURCE_DIR}/tests/keep_output.sh" "${CMAKE_BINARY_DIR}/failed-tests")
foreach(suffix IN ITEMS "" "-tsan")
  add_test(NAME router.router_test${suffix}
    COMMAND ${keep} "$<TARGET_FILE:router_test${suffix}>" "$<TARGET_FILE:test_broker>")
  set(tests router.router_test${suffix})
  # Rate changes and recovery, from the specification, in groups that take less than 40 s each.
  foreach(group IN ITEMS changes losses waits)
    add_test(NAME router.recovery_test${suffix}-${group}
      COMMAND ${keep} "$<TARGET_FILE:recovery_test${suffix}>" "$<TARGET_FILE:test_broker>" ${group})
    list(APPEND tests router.recovery_test${suffix}-${group})
  endforeach()
  # The operating modes, from the specification: all groups at once, in less than 30 s.
  add_test(NAME router.modes_test${suffix}
    COMMAND ${keep} "$<TARGET_FILE:modes_test${suffix}>" "$<TARGET_FILE:test_broker>")
  list(APPEND tests router.modes_test${suffix})
  # Another processor while the router runs, levels, and waiting at the start.
  add_test(NAME router.change_test${suffix}
    COMMAND ${keep} "$<TARGET_FILE:change_test${suffix}>" "$<TARGET_FILE:test_broker>")
  list(APPEND tests router.change_test${suffix})
  set_tests_properties(${tests} PROPERTIES TIMEOUT 180
    ENVIRONMENT "TSAN_OPTIONS=halt_on_error=1")
endforeach()
add_test(NAME router.router_test-silent COMMAND router_test "$<TARGET_FILE:test_broker>" silent)
set_tests_properties(router.router_test-silent PROPERTIES TIMEOUT 60)

# The parts that router_test has fakes for, and the queue between two threads.
vspk_router_part_test(parts_test)
vspk_router_part_test(parts_test-tsan -fsanitize=thread)
vspk_router_part_test(parts_test-asan -fsanitize=address,undefined -fno-sanitize-recover=all)
set_tests_properties(router.parts_test-tsan PROPERTIES ENVIRONMENT "TSAN_OPTIONS=halt_on_error=1")

# The C API, from C and from Swift. Neither starts an output.
add_executable(api_test api_test.c)
target_include_directories(api_test PRIVATE "${CMAKE_SOURCE_DIR}/protocol/tests")
target_link_libraries(api_test PRIVATE vspk-router vspk-protocol)
add_test(NAME router.api_test COMMAND api_test)
add_test(NAME router.swift_test COMMAND /bin/bash "${CMAKE_CURRENT_SOURCE_DIR}/swift_test.sh"
  "${CMAKE_CURRENT_SOURCE_DIR}/../include" "$<TARGET_FILE_DIR:vspk-router>"
  "${CMAKE_CURRENT_BINARY_DIR}/swift" "${CMAKE_OSX_DEPLOYMENT_TARGET}")
set_tests_properties(router.api_test PROPERTIES TIMEOUT 180)
set_tests_properties(router.swift_test PROPERTIES TIMEOUT 300)
