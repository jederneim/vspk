// SPDX-License-Identifier: BSL-1.0
#include "downmix.h"

#include <cstddef>

#include "vspk/protocol.h"

namespace vspk {
namespace {

enum Channel : std::size_t { kL, kR, kC, kLfe, kLs, kRs, kRls, kRrs };
static_assert(kRrs + 1 == VSPK_CHANNELS);

constexpr float kMinus3dB = 0.70710678f;

}  // namespace

void Downmix::process(const float *in, float *out, std::uint32_t frames) VSPK_REALTIME {
    for (std::size_t f = 0; f < frames; f++) {
        const float *x = in + f * VSPK_CHANNELS;
        out[2 * f] = gain_ * (x[kL] + kMinus3dB * (x[kC] + x[kLs] + x[kRls]));
        out[2 * f + 1] = gain_ * (x[kR] + kMinus3dB * (x[kC] + x[kRs] + x[kRrs]));
    }
}

}  // namespace vspk
