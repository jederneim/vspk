# SPDX-License-Identifier: BSL-1.0

# Attaches to the broker in any role. Installed with the CLI in the development requirement.
add_executable(vspk-testclient testclient.c)
target_link_libraries(vspk-testclient PRIVATE vspk-protocol)
vspk_sign(vspk-testclient "${VSPK_BASE_ID}.testclient")

add_test(NAME devctl COMMAND /bin/bash "${CMAKE_CURRENT_SOURCE_DIR}/devctl-test.sh"
  "${CMAKE_SOURCE_DIR}" "${CMAKE_BINARY_DIR}")
set_tests_properties(devctl PROPERTIES FIXTURES_REQUIRED stage)
add_test(NAME stage COMMAND ${CMAKE_COMMAND} --build "${CMAKE_BINARY_DIR}" --target stage)
set_tests_properties(stage PROPERTIES FIXTURES_SETUP stage)
