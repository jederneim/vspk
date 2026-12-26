// SPDX-License-Identifier: BSL-1.0
#pragma once

// Marks a function that the render callback may call: no locks, allocation, system calls, logging,
// Objective-C or Swift, and no exceptions. Where the compiler knows function effects, calling
// anything else from such a function is a warning, and so an error in this project.
#if defined(__has_cpp_attribute)
#if __has_cpp_attribute(clang::nonblocking)
#define VSPK_REALTIME noexcept [[clang::nonblocking]]
#endif
#endif
#ifndef VSPK_REALTIME
#define VSPK_REALTIME noexcept
#endif
