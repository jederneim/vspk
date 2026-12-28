// SPDX-License-Identifier: BSL-1.0
#pragma once

#include "processor.h"

namespace vspk {

inline constexpr float kDefaultDownmixGain = 0.5f;

// The built-in processor: L = gain * (FL + 0.707 * (C + Ls + Rls)), R alike, LFE ignored.
class Downmix final : public Processor {
public:
    explicit Downmix(float gain = kDefaultDownmixGain) : gain_(gain) {}

    void prepare(double, std::uint32_t) override {}
    bool slow_to_prepare() const override { return false; }
    std::uint32_t latency_frames() const override { return 0; }
    void process(const float *in, float *out, std::uint32_t frames) VSPK_REALTIME override;

private:
    float gain_;
};

}  // namespace vspk
