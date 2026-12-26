// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <cstdint>
#include <optional>

#include "vspk/protocol.h"

namespace vspk {

inline constexpr std::uint32_t kDefaultMarginFrames = 256;

// Frames from a sample's presentation by the virtual device to its output (SPEC 5.2). Empty if
// the ring is too small for it: such an output is refused.
constexpr std::optional<std::uint32_t> latency_target(
    std::uint32_t io_buffer_frames, std::uint32_t safety_offset_frames,
    std::uint32_t margin_frames = kDefaultMarginFrames) {
    const std::uint64_t target =
        std::uint64_t{2} * io_buffer_frames + safety_offset_frames + margin_frames;
    if (target > VSPK_RING_FRAMES / 2) return std::nullopt;
    return static_cast<std::uint32_t>(target);
}

}  // namespace vspk
