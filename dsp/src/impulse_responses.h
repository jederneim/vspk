// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "vspk/protocol.h"

namespace vspk {

inline constexpr std::size_t kEars = 2;  // left, right

// What the IR builder hands to the convolver: one response per channel and ear, for one rate.
struct ImpulseResponses {
    double rate = 0;
    // Frames before the first sound reaches an ear. They are part of the responses.
    std::uint32_t latency_frames = 0;
    // [channel][ear]. Lengths may differ, and be 0.
    std::array<std::array<std::vector<float>, kEars>, VSPK_CHANNELS> h;
};

}  // namespace vspk
