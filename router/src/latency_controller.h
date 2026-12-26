// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <cstdint>
#include <optional>

namespace vspk {

// Pulls the measured latency to the target by a small change of the virtual device's rate (SPEC
// 5.3, F-17). Not for the render thread.
class LatencyController {
public:
    static constexpr double kSmoothingSeconds = 10;
    static constexpr double kCorrectionSeconds = 60;
    static constexpr double kLimitPpm = 50;

    // Also resets.
    void configure(std::uint32_t sample_rate, std::uint32_t target_frames);

    // Forgets the measurements: the sound was placed again. The correction returns to 0.
    void reset();

    // Takes the mean latency since the last call, `seconds` ago, and returns the correction.
    // Without a measurement the correction stays as it is.
    double update(std::optional<double> latency_frames, double seconds);

    // For the virtual device's rate, in ppm. Positive if the latency is below the target.
    double correction_ppm() const { return correction_ppm_; }

    std::optional<double> smoothed_latency() const { return smoothed_; }

private:
    double sample_rate_ = 0;
    double target_ = 0;
    std::optional<double> smoothed_;
    double correction_ppm_ = 0;
};

}  // namespace vspk
