// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <cstddef>
#include <vector>

#include "processor.h"

namespace vspk {

inline constexpr float kDefaultDownmixGain = 0.5f;

// The built-in processor: L = gain * (FL + 0.707 * (C + Ls + Rls)), R alike, LFE ignored.
class Downmix final : public Processor {
public:
    // delay_seconds: to have the latency of another processor, so that one can replace the other
    // without a new output.
    explicit Downmix(float gain = kDefaultDownmixGain, double delay_seconds = 0)
        : gain_(gain), delay_seconds_(delay_seconds) {}

    void prepare(double sample_rate, std::uint32_t max_frames) override;
    bool slow_to_prepare() const override { return false; }
    std::uint32_t latency_frames() const override {
        return static_cast<std::uint32_t>(delay_.size() / 2);
    }
    void process(const float *in, float *out, std::uint32_t frames) VSPK_REALTIME override;

private:
    const float gain_;
    const double delay_seconds_;
    std::vector<float> delay_;  // the last frames of the output, a ring
    std::size_t position_ = 0;
};

}  // namespace vspk
