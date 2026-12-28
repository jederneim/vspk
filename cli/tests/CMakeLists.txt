# SPDX-License-Identifier: BSL-1.0
function(vspk_cli_test name source)
  add_executable(${name} ${name}.cpp "${CMAKE_CURRENT_SOURCE_DIR}/../${source}")
  if(source STREQUAL options.cpp)
    target_sources(${name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../control.cpp"
      "${CMAKE_CURRENT_SOURCE_DIR}/../set_options.cpp")
  endif()
  target_include_directories(${name} PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_SOURCE_DIR}/protocol/tests")
  target_compile_options(${name} PRIVATE -fsanitize=address,undefined -fno-sanitize-recover=all)
  target_link_options(${name} PRIVATE -fsanitize=address,undefined)
  target_compile_definitions(${name} PRIVATE VSPK_DEV_COMMANDS=1)
  target_link_libraries(${name} PRIVATE vspk-control vspk-router vspk-protocol)
  add_test(NAME cli.${name} COMMAND ${name} ${ARGN})
  set_tests_properties(cli.${name} PROPERTIES TIMEOUT 60)
endfunction()

vspk_cli_test(options_test options.cpp)
vspk_cli_test(interrupt_test interrupt.cpp)
vspk_cli_test(stats_test stats.cpp)
set(wav_directory "${CMAKE_CURRENT_BINARY_DIR}/wav")
vspk_cli_test(wav_test wav.cpp "${wav_directory}")
set_tests_properties(cli.wav_test PROPERTIES FIXTURES_SETUP wav_files)
add_test(NAME cli.wav_reader COMMAND /usr/bin/python3 "${CMAKE_CURRENT_SOURCE_DIR}/wav_test.py"
  "${CMAKE_SOURCE_DIR}/tests" "${wav_directory}")
set_tests_properties(cli.wav_reader PROPERTIES FIXTURES_REQUIRED wav_files)

vspk_cli_test(wav_reader_test wav_reader.cpp "${CMAKE_CURRENT_BINARY_DIR}/wav_reader")

function(vspk_cli_command_test name target variant)
  add_test(NAME cli.${name} COMMAND /bin/bash "${CMAKE_CURRENT_SOURCE_DIR}/cli_test.sh"
    "$<TARGET_FILE:${target}>" ${variant} "${CMAKE_SOURCE_DIR}/dsp/data")
  set_tests_properties(cli.${name} PROPERTIES TIMEOUT 180)
endfunction()
if(VSPK_DEV_COMMANDS)
  vspk_cli_command_test(cli_test vspk-cli development)
  vspk_cli_command_test(cli_test-release vspk-cli-release release)
else()
  vspk_cli_command_test(cli_test vspk-cli release)
endif()
