# SPDX-License-Identifier: BSL-1.0

# Attaches to the broker in any role. Installed with the CLI in the development requirement.
add_executable(vspk-testclient testclient.c abuse.c ring.c)
target_link_libraries(vspk-testclient PRIVATE vspk-protocol)
vspk_sign(vspk-testclient "${VSPK_BASE_ID}.testclient")

# Test tones, and a client's view of a device. Copied to the test Mac by driver-live.sh.
add_executable(vspk-tone tone.c)
target_link_libraries(vspk-tone PRIVATE "-framework AudioToolbox" "-framework CoreAudio"
  "-framework CoreFoundation")
vspk_sign(vspk-tone "${VSPK_BASE_ID}.test.tone")

# Load for endurance-live.sh.
add_executable(vspk-load load.c)

# An app for modes-live.sh.
add_executable(vspk-testapp app.m)
target_link_libraries(vspk-testapp PRIVATE "-framework AppKit")

# A client of the daemon for daemon-live.sh.
add_executable(vspk-watch watch.c)
target_link_libraries(vspk-watch PRIVATE vspk-control)
target_link_options(vspk-watch PRIVATE -lc++)

# The daemon's router in the form of `vspk run --stats`, for endurance-live.sh and sleep-live.sh.
add_executable(vspk-daemon-stats daemon_stats.cpp "${CMAKE_SOURCE_DIR}/cli/stats.cpp")
target_include_directories(vspk-daemon-stats PRIVATE "${CMAKE_SOURCE_DIR}/cli")
target_link_libraries(vspk-daemon-stats PRIVATE vspk-control)

# Tells a machine that pauses from a router that does. Signed, so that it needs no permission as a job.
add_executable(vspk-witness witness.c)
target_link_libraries(vspk-witness PRIVATE "-framework CoreAudio" "-framework CoreFoundation")
vspk_sign(vspk-witness "${VSPK_BASE_ID}.test.witness")

# A broker of another protocol version, for recovery-live.sh. It passes for the real one with devctl.
add_executable(vspk-broker-next "${CMAKE_SOURCE_DIR}/broker/main.c"
  "${CMAKE_SOURCE_DIR}/broker/checker.c" "${CMAKE_SOURCE_DIR}/broker/policy.c"
  "${CMAKE_SOURCE_DIR}/broker/requirement.c" "${CMAKE_SOURCE_DIR}/broker/server.c"
  "${CMAKE_SOURCE_DIR}/broker/state.c")
target_compile_definitions(vspk-broker-next PRIVATE VSPK_PROTOCOL_VERSION=2u)
target_include_directories(vspk-broker-next PRIVATE "${CMAKE_SOURCE_DIR}/broker")
target_link_libraries(vspk-broker-next PRIVATE vspk-protocol
  "-framework CoreFoundation" "-framework Security" bsm)
vspk_sign(vspk-broker-next "${VSPK_BASE_ID}.broker")

add_test(NAME analyze_wav COMMAND /usr/bin/python3
  "${CMAKE_CURRENT_SOURCE_DIR}/analyze_wav_test.py")

add_test(NAME check_tone COMMAND /usr/bin/python3
  "${CMAKE_CURRENT_SOURCE_DIR}/check_tone_test.py")

add_test(NAME router_stats COMMAND /usr/bin/python3
  "${CMAKE_CURRENT_SOURCE_DIR}/router_stats_test.py")

add_test(NAME check_fades COMMAND /usr/bin/python3
  "${CMAKE_CURRENT_SOURCE_DIR}/check_fades_test.py")

add_test(NAME devctl COMMAND /bin/bash "${CMAKE_CURRENT_SOURCE_DIR}/devctl-test.sh"
  "${CMAKE_SOURCE_DIR}" "${CMAKE_BINARY_DIR}")
set_tests_properties(devctl PROPERTIES FIXTURES_REQUIRED stage)
add_test(NAME stage COMMAND ${CMAKE_COMMAND} --build "${CMAKE_BINARY_DIR}" --target stage)
set_tests_properties(stage PROPERTIES FIXTURES_SETUP stage)

# The broker's checks, against the real server run as this user. The installed broker is checked
# by broker-live.sh.
add_test(NAME broker.checks COMMAND /bin/bash "${CMAKE_CURRENT_SOURCE_DIR}/broker-checks.sh"
  local "$<TARGET_FILE:test_broker>" "$<TARGET_FILE:vspk-testclient>")
set_tests_properties(broker.checks PROPERTIES TIMEOUT 120)
