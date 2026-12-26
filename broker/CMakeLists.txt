# SPDX-License-Identifier: BSL-1.0
add_executable(vspk-broker placeholder.c)
set_target_properties(vspk-broker PROPERTIES OUTPUT_NAME "${VSPK_BASE_ID}.broker")
target_link_libraries(vspk-broker PRIVATE vspk-protocol)
vspk_sign(vspk-broker "${VSPK_BASE_ID}.broker")

add_test(NAME plist.broker COMMAND /usr/bin/plutil -lint
  "${CMAKE_CURRENT_SOURCE_DIR}/${VSPK_BASE_ID}.broker.plist")
