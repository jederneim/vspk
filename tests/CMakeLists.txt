# SPDX-License-Identifier: BSL-1.0

# Attaches to the broker in any role. Installed with the CLI in the development requirement.
add_executable(vspk-testclient testclient.c)
target_link_libraries(vspk-testclient PRIVATE vspk-protocol)
vspk_sign(vspk-testclient "${VSPK_BASE_ID}.testclient")

