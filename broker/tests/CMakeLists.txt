# SPDX-License-Identifier: BSL-1.0
add_executable(test_broker test_broker.c)
target_link_libraries(test_broker PRIVATE vspk-broker-core)

# One with another protocol version. The router's recovery_test finds it next to test_broker.
get_target_property(broker_sources vspk-broker-core SOURCES)
list(TRANSFORM broker_sources PREPEND "${PROJECT_SOURCE_DIR}/broker/")
add_executable(test_broker-v2 test_broker.c ${broker_sources})
target_compile_definitions(test_broker-v2 PRIVATE VSPK_PROTOCOL_VERSION=2u)
target_include_directories(test_broker-v2 PRIVATE "${PROJECT_SOURCE_DIR}/broker")
target_link_libraries(test_broker-v2 PRIVATE vspk-protocol
  "-framework CoreFoundation" "-framework Security" bsm)

# Unit tests written from the specification. Each also runs with AddressSanitizer and
# UndefinedBehaviorSanitizer, with the broker's sources compiled in so that they are checked too.
function(vspk_broker_test name)
  add_executable(${name} ${name}.c)
  target_link_libraries(${name} PRIVATE vspk-broker-core)

  add_executable(${name}-asan ${name}.c
    "${PROJECT_SOURCE_DIR}/broker/policy.c"
    "${PROJECT_SOURCE_DIR}/broker/requirement.c"
    "${PROJECT_SOURCE_DIR}/broker/state.c")
  target_include_directories(${name}-asan PRIVATE "${PROJECT_SOURCE_DIR}/broker")
  target_compile_options(${name}-asan PRIVATE
    -fsanitize=address,undefined -fno-sanitize-recover=all)
  target_link_options(${name}-asan PRIVATE -fsanitize=address,undefined)
  target_link_libraries(${name}-asan PRIVATE vspk-protocol
    "-framework CoreFoundation" "-framework Security" bsm)

  foreach(target IN ITEMS ${name} ${name}-asan)
    target_include_directories(${target} PRIVATE "${PROJECT_SOURCE_DIR}/protocol/tests")
    # requirement_test checks its own signature; the linker signs only arm64 code. Without the
    # hardened runtime, which would refuse the sanitizer's library.
    add_custom_command(TARGET ${target} POST_BUILD
      COMMAND /usr/bin/codesign --force --sign - --timestamp=none
        --identifier "${VSPK_BASE_ID}.test.${target}" "$<TARGET_FILE:${target}>"
      VERBATIM)
    add_test(NAME broker.${target} COMMAND ${target})
    set_tests_properties(broker.${target} PROPERTIES TIMEOUT 30)
  endforeach()
endfunction()

vspk_broker_test(policy_test)
vspk_broker_test(state_test)
vspk_broker_test(requirement_test)
