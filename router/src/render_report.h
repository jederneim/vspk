// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace vspk {

// What the render callback tells the control thread, published as a whole after every callback.
// Counters only grow. Eight bytes per field, so that it can be copied word by word.
struct RenderReport {
    std::uint64_t callbacks = 0;
    std::uint64_t frames = 0;  // that they asked for

    // The output's last valid time stamp, and how many there have been.
    std::uint64_t time_stamps = 0;
    double output_sample = 0;
    std::uint64_t output_host = 0;

    // See RingReader.
    std::uint64_t playing = 0;  // 0 or 1
    std::uint64_t placement = 0;
    std::uint64_t start = 0;
    std::int64_t spare_frames = 0;
    std::int64_t least_ahead_frames = INT64_MAX;  // if there is none

    // Sum and number of the latencies measured since this placement, in frames.
    double latency_sum = 0;
    std::uint64_t latency_count = 0;

    std::uint64_t late_frames = 0;
    std::uint64_t lost_frames = 0;
    std::uint64_t skipped_frames = 0;
    std::uint64_t missed_frames = 0;
    std::uint64_t clipped_samples = 0;
};

inline constexpr std::size_t kRenderReportWords = sizeof(RenderReport) / sizeof(std::uint64_t);
static_assert(std::is_trivially_copyable_v<RenderReport>);
static_assert(sizeof(RenderReport) == 17 * sizeof(std::uint64_t), "no padding");

}  // namespace vspk
