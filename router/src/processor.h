// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <cstdint>

#include "realtime.h"

namespace vspk {

// Renders the ring's channels to the two of the output (SPEC 5.5).
class Processor {
public:
    virtual ~Processor() = default;

    // Called before the first process() and whenever the output has been rebuilt, never while
    // process() runs. May allocate. Forgets earlier input.
    virtual void prepare(double sample_rate, std::uint32_t max_frames) = 0;

    // Frames by which the output lags behind the input. Constant after prepare().
    virtual std::uint32_t latency_frames() const = 0;

    // in: frames x VSPK_CHANNELS, out: frames x 2, both interleaved; frames <= max_frames. Called
    // for silence too. The input comes from other processes: it can hold any value, also NaN.
    virtual void process(const float *in, float *out, std::uint32_t frames) VSPK_REALTIME = 0;
};

}  // namespace vspk
