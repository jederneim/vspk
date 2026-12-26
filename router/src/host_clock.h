// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <mach/mach_time.h>

#include <cstdint>

namespace vspk {

// The clock of audio time stamps. It stands still while the Mac sleeps.
inline std::uint64_t host_now() { return mach_absolute_time(); }

inline double host_ticks_per_second() {
    mach_timebase_info_data_t timebase;
    mach_timebase_info(&timebase);
    return 1e9 * timebase.denom / timebase.numer;
}

inline double host_seconds(std::uint64_t from, std::uint64_t to) {
    static const double ticks_per_second = host_ticks_per_second();
    return static_cast<double>(static_cast<std::int64_t>(to - from)) / ticks_per_second;
}

}  // namespace vspk
