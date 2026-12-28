# SPDX-License-Identifier: BSL-1.0
add_executable(vspk-cli control.cpp main.cpp options.cpp run.cpp stats.cpp wav.cpp)
set_target_properties(vspk-cli PROPERTIES OUTPUT_NAME vspk)
target_link_libraries(vspk-cli PRIVATE vspk-router vspk-sofa)
vspk_sign(vspk-cli "${VSPK_BASE_ID}.cli")

add_subdirectory(tests)
