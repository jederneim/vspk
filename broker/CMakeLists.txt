# SPDX-License-Identifier: BSL-1.0

# Everything but the fixed names and paths, so that the tests can run it without root.
add_library(vspk-broker-core STATIC checker.c policy.c requirement.c server.c state.c)
target_include_directories(vspk-broker-core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(vspk-broker-core PUBLIC vspk-protocol
  "-framework CoreFoundation" "-framework Security" bsm)

add_executable(vspk-broker main.c)
set_target_properties(vspk-broker PROPERTIES OUTPUT_NAME "${VSPK_BASE_ID}.broker")
target_link_libraries(vspk-broker PRIVATE vspk-broker-core)
vspk_sign(vspk-broker "${VSPK_BASE_ID}.broker")

add_test(NAME plist.broker COMMAND /usr/bin/plutil -lint
  "${CMAKE_CURRENT_SOURCE_DIR}/${VSPK_BASE_ID}.broker.plist")

add_subdirectory(tests)
