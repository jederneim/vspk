// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include "realtime.h"

namespace vspk {

// Hands stereo audio from the render callback to one other thread. What does not fit is dropped
// and counted. Allocates only when it is made.
class AudioQueue {
public:
    AudioQueue(std::uint32_t sample_rate, std::size_t capacity_frames)
        : rate_(sample_rate), capacity_(std::max<std::size_t>(capacity_frames, 1)),
          samples_(capacity_ * 2) {}

    std::uint32_t sample_rate() const { return rate_; }

    // Render thread.
    void push(const float *stereo, std::uint32_t frames) VSPK_REALTIME {
        const std::uint64_t end = written_.load(std::memory_order_relaxed);
        const std::uint64_t begin = read_.load(std::memory_order_acquire);
        const std::size_t space = capacity_ - static_cast<std::size_t>(end - begin);
        const std::size_t count = std::min<std::size_t>(frames, space);
        const auto at = static_cast<std::size_t>(end % capacity_);
        const std::size_t first = std::min(count, capacity_ - at);
        float *const samples = samples_.data();
        std::memcpy(samples + 2 * at, stereo, 2 * first * sizeof *stereo);
        std::memcpy(samples, stereo + 2 * first, 2 * (count - first) * sizeof *stereo);
        written_.store(end + count, std::memory_order_release);
        if (count < frames) lost_.fetch_add(frames - count, std::memory_order_relaxed);
    }

    // The other thread. Calls take(samples, frames) for what is there now, in one or two pieces.
    template <typename Take>
    void drain(Take take) {
        std::uint64_t begin = read_.load(std::memory_order_relaxed);
        const std::uint64_t end = written_.load(std::memory_order_acquire);
        while (begin < end) {
            const auto at = static_cast<std::size_t>(begin % capacity_);
            const std::size_t count =
                std::min(static_cast<std::size_t>(end - begin), capacity_ - at);
            take(samples_.data() + 2 * at, count);
            begin += count;
            read_.store(begin, std::memory_order_release);
        }
    }

    // Any thread.
    std::uint64_t lost() const { return lost_.load(std::memory_order_relaxed); }

private:
    const std::uint32_t rate_;
    const std::size_t capacity_;
    std::vector<float> samples_;
    alignas(128) std::atomic<std::uint64_t> written_{0};
    std::atomic<std::uint64_t> lost_{0};
    alignas(128) std::atomic<std::uint64_t> read_{0};
};

}  // namespace vspk
