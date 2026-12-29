# SPDX-License-Identifier: BSL-1.0

# What `vspk daemon` runs. A library, so that the tests can run it in their process.
add_library(vspk-daemon STATIC
  src/daemon.cpp
  src/hrtf_store.cpp
  src/rendering.cpp
  src/server.cpp
  src/settings.cpp
  src/speaker_setup.cpp)
target_compile_options(vspk-daemon PRIVATE ${VSPK_LIBRARY_OPTIONS})
target_include_directories(vspk-daemon PUBLIC src "${CMAKE_SOURCE_DIR}/control/src"
  "${CMAKE_SOURCE_DIR}/common")
target_link_libraries(vspk-daemon PUBLIC vspk-control vspk-router vspk-dsp)

add_subdirectory(tests)
