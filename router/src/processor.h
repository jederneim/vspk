// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <cstdint>

#include "realtime.h"

namespace vspk {

// Renders the ring's channels to the two of the output (SPEC 5.5).
class Processor {
public:
    virtual ~Processor() = default;

    // Called before the first process(), and again before the next output or rate that it is used for,
    // never while process() runs. May allocate. Forgets earlier input.
    virtual void prepare(double sample_rate, std::uint32_t max_frames) = 0;

    // Whether prepare() may take longer than the router's control loop can wait. It then runs on
    // another queue, and the output plays silence meanwhile.
    virtual bool slow_to_prepare() const { return true; }

    // Frames by which the output lags behind the input. Constant after prepare().
    virtual std::uint32_t latency_frames() const = 0;

    // in: frames x VSPK_CHANNELS, out: frames x 2, both interleaved; frames <= max_frames. Called
    // for silence too. The input comes from other processes: it can hold any value, also NaN.
    virtual void process(const float *in, float *out, std::uint32_t frames) VSPK_REALTIME = 0;
};

}  // namespace vspk
