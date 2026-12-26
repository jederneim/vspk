// SPDX-License-Identifier: BSL-1.0
#include "output_stage.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>

namespace vspk {

void OutputStage::configure(double sample_rate) {
    ramp_frames_ =
        static_cast<std::uint32_t>(std::max(1.0, std::round(sample_rate * kGainRampSeconds)));
    remaining_ = 0;
    has_gain_ = false;
}

void OutputStage::set_gain(float gain) VSPK_REALTIME {
    if (!has_gain_) {
        has_gain_ = true;
        gain_ = target_ = gain;
    } else if (gain != target_) {
        target_ = gain;
        remaining_ = ramp_frames_;
        step_ = (target_ - gain_) / static_cast<float>(ramp_frames_);
    }
}

void OutputStage::process(float *stereo, std::uint32_t frames) VSPK_REALTIME {
    if (!has_gain_) {
        std::memset(stereo, 0, std::size_t{frames} * 2 * sizeof *stereo);
        return;
    }
    for (std::size_t f = 0; f < frames; f++) {
        if (remaining_ > 0) gain_ = --remaining_ > 0 ? gain_ + step_ : target_;
        for (std::size_t c = 0; c < 2; c++) {
            float &v = stereo[2 * f + c];
            v *= gain_;
            if (v >= -1.0f && v <= 1.0f) continue;
            v = v > 1.0f ? 1.0f : v < -1.0f ? -1.0f : 0.0f;
            clipped_++;
        }
    }
}

}  // namespace vspk
