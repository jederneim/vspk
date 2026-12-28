# SPDX-License-Identifier: BSL-1.0
cmake_minimum_required(VERSION 3.24)

# Both must be set before project() to take effect.
set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64" CACHE STRING "Architectures to build")
set(CMAKE_OSX_DEPLOYMENT_TARGET "12.0" CACHE STRING "Oldest supported macOS")

project(vspk VERSION 0.1.0 LANGUAGES C CXX OBJC OBJCXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_OBJCXX_STANDARD 20)
set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
set(CMAKE_OBJCXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

add_compile_options(-Wall -Wextra -Wshadow -Wconversion -Wundef -Wunguarded-availability -Werror)

# For the libraries: at exit() their queues and threads may still run, so no static may be destroyed then.
set(VSPK_LIBRARY_OPTIONS -Wexit-time-destructors)

option(VSPK_DEV_COMMANDS
  "Commands of vspk that return other programs' audio; off for a release (docs/SPEC.md 7.1)" ON)

include(cmake/VspkSign.cmake)

set(VSPK_BASE_ID "io.github.jederneim.vspk")

enable_testing()

add_subdirectory(protocol)
add_subdirectory(broker)
add_subdirectory(driver)
add_subdirectory(router)
add_subdirectory(control)
add_subdirectory(third_party/libmysofa)
add_subdirectory(dsp)
add_subdirectory(daemon)
add_subdirectory(cli)
add_subdirectory(app)
add_subdirectory(tests)

# Everything the deploy script installs, under the names the devctl wrapper expects.
set(VSPK_STAGE_DIR "${CMAKE_BINARY_DIR}/stage")
add_custom_target(stage
  COMMAND ${CMAKE_COMMAND} -E rm -rf "${VSPK_STAGE_DIR}"
  COMMAND ${CMAKE_COMMAND} -E make_directory "${VSPK_STAGE_DIR}"
  COMMAND ${CMAKE_COMMAND} -E copy_directory
    "$<TARGET_BUNDLE_DIR:vspk-driver>" "${VSPK_STAGE_DIR}/VirtualSpeakers.driver"
  COMMAND ${CMAKE_COMMAND} -E copy_directory
    "${VSPK_APP_DIR}" "${VSPK_STAGE_DIR}/Virtual Speakers.app"
  COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:vspk-broker>"
    "${CMAKE_SOURCE_DIR}/broker/${VSPK_BASE_ID}.broker.plist"
    "${CMAKE_SOURCE_DIR}/daemon/${VSPK_BASE_ID}.router.plist"
    "$<TARGET_FILE:vspk-testclient>" "${VSPK_STAGE_DIR}"
  DEPENDS vspk-driver vspk-broker vspk-app vspk-testclient
  VERBATIM)
