# SPDX-License-Identifier: BSL-1.0
add_executable(vspk-cli placeholder.cpp)
set_target_properties(vspk-cli PROPERTIES OUTPUT_NAME vspk)
vspk_sign(vspk-cli "${VSPK_BASE_ID}.cli")
