# SPDX-License-Identifier: BSL-1.0
add_library(vspk-protocol INTERFACE)
target_include_directories(vspk-protocol INTERFACE include)
target_compile_features(vspk-protocol INTERFACE c_std_17 cxx_std_20)

add_subdirectory(tests)
