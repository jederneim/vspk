// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <algorithm>
#include <cstdint>

#include "vspk/protocol.h"
#include "vspk/types.h"

namespace vspk {

// The IO buffer that a router wants on its output.
struct BufferChoice {
    vspk_buffer step = VSPK_BUFFER_FRAMES;
    std::uint32_t frames = 0;  // for VSPK_BUFFER_FRAMES; 0 = as it is
};

// What a device allows, in frames.
struct BufferRange {
    std::uint32_t least = 1;
    std::uint32_t most = UINT32_MAX;
};

// The frames of a step before any limit (SPEC 5.1): about the same time at every rate, 10 ms for the middle
// one. From 44.1 to 192 kHz they are measured (F-132 to F-136).
constexpr std::uint32_t step_frames(vspk_buffer step, std::uint32_t rate) {
    const std::uint32_t standard = rate <= 8000    ? 64
                                   : rate <= 16000 ? 128
                                   : rate <= 32000 ? 256
                                   : rate <= 48000 ? 512
                                   : rate <= 96000 ? 1024
                                                   : 2048;
    return step == VSPK_BUFFER_LOW_LATENCY ? standard / 2
           : step == VSPK_BUFFER_STABLE    ? standard * 2
                                           : standard;
}

// The frames to ask a device for; 0 = none. A step is made smaller if the latency target would not fit the
// ring otherwise (SPEC 5.2). A number of frames is not: such an output is refused.
constexpr std::uint32_t wanted_buffer(const BufferChoice &choice, std::uint32_t rate, const BufferRange &range,
                                      std::uint32_t safety_offset_frames, std::uint32_t margin_frames) {
    std::uint64_t frames = choice.frames;
    if (choice.step != VSPK_BUFFER_FRAMES) {
        const std::uint64_t most = VSPK_RING_FRAMES / 2, rest = std::uint64_t{safety_offset_frames} + margin_frames;
        frames = std::min<std::uint64_t>(step_frames(choice.step, rate), (most - std::min(most, rest)) / 2);
    } else if (frames == 0) {
        return 0;
    }
    return static_cast<std::uint32_t>(std::clamp<std::uint64_t>(frames, range.least, range.most));
}

}  // namespace vspk
