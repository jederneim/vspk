# SPDX-License-Identifier: BSL-1.0

# The client of the daemon. Its headers are include/ here and vspk/types.h of the router library, which
# itself is not needed.
add_library(vspk-control STATIC src/api.cpp src/client.cpp src/messages.cpp)
target_compile_options(vspk-control PRIVATE ${VSPK_LIBRARY_OPTIONS})
set_target_properties(vspk-control PROPERTIES OUTPUT_NAME vspkcontrol)
target_include_directories(vspk-control
  PUBLIC include "${CMAKE_SOURCE_DIR}/router/include" PRIVATE src)

add_subdirectory(tests)
