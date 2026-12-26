# SPDX-License-Identifier: BSL-1.0

set(driver_dir "${PROJECT_SOURCE_DIR}/driver")
set(driver_core "${driver_dir}/device.c" "${driver_dir}/io.c" "${driver_dir}/properties.c")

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
