# SPDX-License-Identifier: BSL-1.0

set(driver_dir "${PROJECT_SOURCE_DIR}/driver")
set(driver_core "${driver_dir}/device.c" "${driver_dir}/io.c" "${driver_dir}/properties.c")

# The whole driver in a process of its own, against a real broker run as this user. Also under
# ThreadSanitizer.
function(vspk_driver_process_test name)
  add_executable(${name} driver_test.c "${driver_dir}/driver.c" ${driver_core})
  target_compile_definitions(${name} PRIVATE VSPK_DRIVER_TEST)
  target_compile_options(${name} PRIVATE ${ARGN})
  target_link_options(${name} PRIVATE ${ARGN})
  target_include_directories(${name} PRIVATE "${driver_dir}" "${PROJECT_SOURCE_DIR}/protocol/tests")
  target_link_libraries(${name} PRIVATE vspk-protocol
    "-framework CoreAudio" "-framework CoreFoundation")
  # The test's router.req asks for this identifier.
  add_custom_command(TARGET ${name} POST_BUILD
    COMMAND /usr/bin/codesign --force --sign - --timestamp=none
      --identifier "${VSPK_BASE_ID}.test.driver" "$<TARGET_FILE:${name}>"
    VERBATIM)
  add_test(NAME driver.${name} COMMAND ${name} "$<TARGET_FILE:test_broker>")
  set_tests_properties(driver.${name} PROPERTIES TIMEOUT 120)
endfunction()

vspk_driver_process_test(driver_test)
vspk_driver_process_test(driver_test-tsan -fsanitize=thread)
target_link_libraries(driver_test-tsan PRIVATE vspk-tsan-map)
set_tests_properties(driver.driver_test-tsan PROPERTIES ENVIRONMENT "TSAN_OPTIONS=halt_on_error=1")

# The parts that need no HAL.
function(vspk_driver_unit_test name source)
  add_executable(${name} ${source} ${driver_core})
  target_compile_options(${name} PRIVATE ${ARGN})
  target_link_options(${name} PRIVATE ${ARGN})
  target_include_directories(${name} PRIVATE "${driver_dir}" "${PROJECT_SOURCE_DIR}/protocol/tests")
  target_link_libraries(${name} PRIVATE vspk-protocol
    "-framework CoreAudio" "-framework CoreFoundation")
  add_test(NAME driver.${name} COMMAND ${name})
  set_tests_properties(driver.${name} PROPERTIES TIMEOUT 120)
endfunction()

foreach(name io_test device_test properties_test)
  vspk_driver_unit_test(${name} ${name}.c)
  vspk_driver_unit_test(${name}-san ${name}.c
    -fsanitize=address,undefined -fno-sanitize-recover=undefined)
endforeach()
vspk_driver_unit_test(io_test-tsan io_test.c -fsanitize=thread)
set_tests_properties(driver.io_test-tsan PROPERTIES ENVIRONMENT "TSAN_OPTIONS=halt_on_error=1")
