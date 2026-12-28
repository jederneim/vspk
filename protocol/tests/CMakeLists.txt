# SPDX-License-Identifier: BSL-1.0

# The same sources are built as C17 and as C++20.
function(vspk_protocol_test name)
  foreach(language IN ITEMS c cxx)
    set(target ${name}-${language})
    if(language STREQUAL "c")
      set(source ${name}.c)
    else()
      set(source "${CMAKE_CURRENT_BINARY_DIR}/${name}.cpp")
      file(CONFIGURE OUTPUT "${source}"
        CONTENT "#include \"${CMAKE_CURRENT_SOURCE_DIR}/${name}.c\"\n")
    endif()
    add_executable(${target} ${source})
    target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(${target} PRIVATE vspk-protocol)
    add_test(NAME protocol.${target} COMMAND ${target})
  endforeach()
endfunction()

vspk_protocol_test(protocol_test)
vspk_protocol_test(messages_test)
vspk_protocol_test(stress_test)
vspk_protocol_test(fence_test)

# ThreadSanitizer does not model atomic_thread_fence. That causes no false reports here, and so
# needs no suppression, because every shared access is atomic by itself. It also means that
# ThreadSanitizer only shows the absence of plain data races; the fences are what fence_test is
# for.
foreach(language IN ITEMS c cxx)
  get_target_property(source stress_test-${language} SOURCES)
  add_executable(stress_test-${language}-tsan ${source})
  target_include_directories(stress_test-${language}-tsan PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
  target_compile_options(stress_test-${language}-tsan PRIVATE -fsanitize=thread)
  target_link_options(stress_test-${language}-tsan PRIVATE -fsanitize=thread)
  target_link_libraries(stress_test-${language}-tsan PRIVATE vspk-protocol)
  add_test(NAME protocol.stress_test-${language}-tsan COMMAND stress_test-${language}-tsan)
  set_tests_properties(protocol.stress_test-${language}-tsan PROPERTIES
    ENVIRONMENT "TSAN_OPTIONS=halt_on_error=1")
endforeach()

# Nonsense in the shared memory must not cause undefined behavior.
foreach(language IN ITEMS c cxx)
  get_target_property(source protocol_test-${language} SOURCES)
  add_executable(protocol_test-${language}-asan ${source})
  target_include_directories(protocol_test-${language}-asan PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
  target_compile_options(protocol_test-${language}-asan PRIVATE
    -fsanitize=address,undefined -fno-sanitize-recover=all)
  target_link_options(protocol_test-${language}-asan PRIVATE -fsanitize=address,undefined)
  target_link_libraries(protocol_test-${language}-asan PRIVATE vspk-protocol)
  add_test(NAME protocol.protocol_test-${language}-asan COMMAND protocol_test-${language}-asan)
endforeach()

# For everything that maps the shared memory and is built for ThreadSanitizer.
add_library(vspk-tsan-map INTERFACE)
target_sources(vspk-tsan-map INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/tsan_map.c")
target_compile_definitions(vspk-tsan-map INTERFACE mach_vm_map=vspk_tsan_vm_map
  mach_vm_deallocate=vspk_tsan_vm_deallocate)
add_executable(tsan_map_test tsan_map_test.c)
target_compile_options(tsan_map_test PRIVATE -fsanitize=thread)
target_link_options(tsan_map_test PRIVATE -fsanitize=thread)
target_link_libraries(tsan_map_test PRIVATE vspk-protocol vspk-tsan-map)
add_test(NAME protocol.tsan_map_test COMMAND tsan_map_test)
set_tests_properties(protocol.tsan_map_test PROPERTIES TIMEOUT 60
  ENVIRONMENT "TSAN_OPTIONS=halt_on_error=1")
