# SPDX-License-Identifier: BSL-1.0

# The command with or without what must not be in a release (docs/SPEC.md 7.1).
function(vspk_add_cli target dev_commands)
  add_executable(${target}
    daemon_command.cpp interrupt.cpp main.cpp options.cpp set.cpp set_options.cpp stats.cpp)
  if(dev_commands)
    target_sources(${target} PRIVATE control.cpp render.cpp run.cpp wav.cpp wav_reader.cpp)
    target_compile_definitions(${target} PRIVATE VSPK_DEV_COMMANDS=1)
  else()
    target_compile_definitions(${target} PRIVATE VSPK_DEV_COMMANDS=0)
  endif()
  target_link_libraries(${target} PRIVATE vspk-daemon vspk-control vspk-router vspk-sofa)
  target_compile_definitions(${target} PRIVATE VSPK_VERSION="${PROJECT_VERSION}")
  # Leaves out what no command calls, such as the monitor's access to the audio.
  target_link_options(${target} PRIVATE -Wl,-dead_strip)
  vspk_sign(${target} "${VSPK_BASE_ID}.cli")
endfunction()

vspk_add_cli(vspk-cli ${VSPK_DEV_COMMANDS})
set_target_properties(vspk-cli PROPERTIES OUTPUT_NAME vspk)
if(VSPK_DEV_COMMANDS)
  # So that every run of the tests also builds and tests what a release has.
  vspk_add_cli(vspk-cli-release OFF)
endif()

add_subdirectory(tests)
