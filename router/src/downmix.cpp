// SPDX-License-Identifier: BSL-1.0
#include "downmix.h"

#include <cmath>
#include <cstddef>
#include <utility>

#include "vspk/protocol.h"

namespace vspk {
namespace {

enum Channel : std::size_t { kL, kR, kC, kLfe, kLs, kRs, kRls, kRrs };
static_assert(kRrs + 1 == VSPK_CHANNELS);

constexpr float kMinus3dB = 0.70710678f;

}  // namespace

void Downmix::prepare(double sample_rate, std::uint32_t) {
    delay_.assign(2 * static_cast<std::size_t>(std::lround(delay_seconds_ * sample_rate)), 0.0f);
    position_ = 0;
}

void Downmix::process(const float *in, float *out, std::uint32_t frames) VSPK_REALTIME {
    for (std::size_t f = 0; f < frames; f++) {
        const float *x = in + f * VSPK_CHANNELS;
        out[2 * f] = gain_ * (x[kL] + kMinus3dB * (x[kC] + x[kLs] + x[kRls]));
        out[2 * f + 1] = gain_ * (x[kR] + kMinus3dB * (x[kC] + x[kRs] + x[kRrs]));
    }
    if (delay_.empty()) return;
    for (std::size_t i = 0; i < std::size_t{frames} * 2; i++) {
        std::swap(out[i], delay_[position_]);
        if (++position_ == delay_.size()) position_ = 0;
    }
}

}  // namespace vspk
