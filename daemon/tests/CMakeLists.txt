# SPDX-License-Identifier: BSL-1.0
add_executable(settings_test settings_test.cpp "${CMAKE_CURRENT_SOURCE_DIR}/../src/settings.cpp"
  "${CMAKE_SOURCE_DIR}/control/src/messages.cpp" "${CMAKE_SOURCE_DIR}/common/plist_file.cpp")
target_include_directories(settings_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../src"
  "${CMAKE_SOURCE_DIR}/control/src" "${CMAKE_SOURCE_DIR}/control/include" "${CMAKE_SOURCE_DIR}/common"
  "${CMAKE_SOURCE_DIR}/router/include" "${CMAKE_SOURCE_DIR}/dsp/src" "${CMAKE_SOURCE_DIR}/protocol/tests")
target_link_libraries(settings_test PRIVATE vspk-protocol "-framework CoreFoundation")
target_compile_options(settings_test PRIVATE -fsanitize=address,undefined -fno-sanitize-recover=all)
target_link_options(settings_test PRIVATE -fsanitize=address,undefined)
add_test(NAME daemon.settings_test COMMAND settings_test)
set_tests_properties(daemon.settings_test PROPERTIES TIMEOUT 60)

# The daemon and its clients in one process, connected by XPC, in the world of the router's tests: a real
# broker run as this user, and outputs that need no hardware. Also under ThreadSanitizer, with all sources
# compiled in.
function(vspk_daemon_test name)
  add_executable(${name} daemon_test.cpp)
  add_dependencies(${name} test_broker vspk-cli)
  target_include_directories(${name} PRIVATE "${CMAKE_SOURCE_DIR}/router/src"
    "${CMAKE_SOURCE_DIR}/router/tests" "${CMAKE_SOURCE_DIR}/protocol/tests"
    "${CMAKE_SOURCE_DIR}/dsp/tests")
  if(ARGN)
    foreach(library IN ITEMS vspk-router-core vspk-router vspk-control vspk-dsp vspk-daemon)
      get_target_property(sources ${library} SOURCES)
      get_target_property(directory ${library} SOURCE_DIR)
      foreach(source IN LISTS sources)
        if(source MATCHES "TARGET_OBJECTS")
          continue()
        elseif(NOT IS_ABSOLUTE "${source}")
          set(source "${directory}/${source}")
        endif()
        target_sources(${name} PRIVATE "${source}")
      endforeach()
    endforeach()
    set_source_files_properties("${CMAKE_SOURCE_DIR}/router/src/apps.mm" PROPERTIES
      COMPILE_OPTIONS -fobjc-arc)
    target_include_directories(${name} PRIVATE "${CMAKE_SOURCE_DIR}/daemon/src"
      "${CMAKE_SOURCE_DIR}/control/src" "${CMAKE_SOURCE_DIR}/control/include"
      "${CMAKE_SOURCE_DIR}/router/include" "${CMAKE_SOURCE_DIR}/common" "${CMAKE_SOURCE_DIR}/dsp/src")
    target_link_libraries(${name} PRIVATE vspk-tsan-map)
    target_compile_options(${name} PRIVATE ${ARGN})
    target_link_options(${name} PRIVATE ${ARGN})
    target_link_libraries(${name} PRIVATE "-framework AppKit" "-framework AudioToolbox"
      "-framework Accelerate" "-framework CoreAudio" "-framework CoreFoundation" "-framework IOKit")
  else()
    target_link_libraries(${name} PRIVATE vspk-daemon)
  endif()
  target_link_libraries(${name} PRIVATE vspk-protocol)
  # As for the router's tests.
  add_custom_command(TARGET ${name} POST_BUILD
    COMMAND /usr/bin/codesign --force --sign - --timestamp=none
      --identifier "${VSPK_BASE_ID}.test.router" "$<TARGET_FILE:${name}>"
    VERBATIM)
  add_test(NAME daemon.${name} COMMAND
    "${CMAKE_SOURCE_DIR}/tests/keep_output.sh" "${CMAKE_BINARY_DIR}/failed-tests"
    "$<TARGET_FILE:${name}>" "$<TARGET_FILE:test_broker>"
    "$<TARGET_FILE:vspk-cli>" "${CMAKE_SOURCE_DIR}/dsp/data")
  set_tests_properties(daemon.${name} PROPERTIES TIMEOUT 180
    ENVIRONMENT "TSAN_OPTIONS=halt_on_error=1")
endfunction()
vspk_daemon_test(daemon_test)
vspk_daemon_test(daemon_test-tsan -fsanitize=thread)
