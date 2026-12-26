// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace vspk {

// Offset of the output's real sample rate from its nominal one: the least-squares slope over the
// render time stamps of the last 60 s, one per second (SPEC 5.3, F-14). Not for the render thread.
class RateEstimator {
public:
    static constexpr double kWindowSeconds = 60;
    static constexpr double kUsableSeconds = 30;

    explicit RateEstimator(double ticks_per_second) : ticks_per_second_(ticks_per_second) {}

    // Forgets everything: another rate or device, or the output was started again.
    void reset(std::uint32_t nominal_rate);

    // Adds a render time stamp. Ignores one that follows the last by less than half a second. A
    // time stamp that does not continue the time line within 2 ms starts over.
    void add(double sample, std::uint64_t host);

    // Host time that the time stamps cover.
    double seconds() const;

    // In ppm, positive if the output runs fast. Empty before 30 s.
    std::optional<double> offset_ppm() const;

private:
    struct Point {
        double sample;
        std::uint64_t host;
    };

    double seconds_between(std::uint64_t from, std::uint64_t to) const;

    double ticks_per_second_;
    double nominal_rate_ = 0;
    std::array<Point, 128> points_{};  // a ring
    std::size_t first_ = 0;
    std::size_t count_ = 0;
};

}  // namespace vspk
