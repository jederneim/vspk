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

add_test(NAME analyze_wav COMMAND /usr/bin/python3
  "${CMAKE_CURRENT_SOURCE_DIR}/analyze_wav_test.py")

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
