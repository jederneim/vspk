# SPDX-License-Identifier: BSL-1.0
add_executable(messages_test messages_test.cpp "${CMAKE_CURRENT_SOURCE_DIR}/../src/messages.cpp")
target_include_directories(messages_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../src"
  "${CMAKE_CURRENT_SOURCE_DIR}/../include" "${CMAKE_SOURCE_DIR}/router/include"
  "${CMAKE_SOURCE_DIR}/protocol/tests")
target_link_libraries(messages_test PRIVATE vspk-protocol)
target_compile_options(messages_test PRIVATE
  -fsanitize=address,undefined,float-cast-overflow -fno-sanitize-recover=all)
target_link_options(messages_test PRIVATE -fsanitize=address,undefined)
add_test(NAME control.messages_test COMMAND messages_test)

# Neither needs a daemon. From Swift too, to see that the module is complete without the router library.
add_executable(control_api_test api_test.c)
target_include_directories(control_api_test PRIVATE "${CMAKE_SOURCE_DIR}/protocol/tests")
target_link_libraries(control_api_test PRIVATE vspk-control vspk-protocol)
target_link_options(control_api_test PRIVATE -lc++)
add_test(NAME control.api_test COMMAND control_api_test)
add_test(NAME control.swift_test COMMAND /bin/bash "${CMAKE_CURRENT_SOURCE_DIR}/swift_test.sh"
  "${CMAKE_CURRENT_SOURCE_DIR}/../include" "${CMAKE_SOURCE_DIR}/router/include"
  "$<TARGET_FILE_DIR:vspk-control>" "${CMAKE_CURRENT_BINARY_DIR}/swift"
  "${CMAKE_OSX_DEPLOYMENT_TARGET}")
set_tests_properties(control.messages_test control.api_test PROPERTIES TIMEOUT 120)
set_tests_properties(control.swift_test PROPERTIES TIMEOUT 300)
