// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <cstdint>

#include "realtime.h"

namespace vspk {

inline constexpr double kGainRampSeconds = 0.010;

// Applies the volume with a linear ramp on changes, then limits the samples to +-1.
class OutputStage {
public:
    // Only while no callback runs. The next gain applies at once, without a ramp.
    void configure(double sample_rate);

    // The gain to reach, 0 to 1. A change starts a ramp from the current gain.
    void set_gain(float gain) VSPK_REALTIME;

    // Works in place on frames x 2 interleaved samples. Before the first set_gain it plays silence.
    void process(float *stereo, std::uint32_t frames) VSPK_REALTIME;

    // Samples limited so far, including those that were not a number and became 0.
    std::uint64_t clipped() const VSPK_REALTIME { return clipped_; }

private:
    std::uint32_t ramp_frames_ = 1;
    std::uint32_t remaining_ = 0;  // frames left in the ramp
    bool has_gain_ = false;
    float gain_ = 0;
    float target_ = 0;
    float step_ = 0;
    std::uint64_t clipped_ = 0;
};

}  // namespace vspk
