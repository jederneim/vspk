// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <cstdint>

namespace vspk {

// When the first frame of a render callback's buffer will be presented by the output device, as
// in an AudioTimeStamp. Without both valid parts the callback goes on from the previous one.
struct OutputTime {
    double sample = 0;       // on the output device's own time line
    std::uint64_t host = 0;  // host ticks
    bool sample_valid = false;
    bool host_valid = false;
};

}  // namespace vspk
