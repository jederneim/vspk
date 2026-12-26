// SPDX-License-Identifier: BSL-1.0
#include "latency_controller.h"

#include <algorithm>
#include <cmath>

namespace vspk {

void LatencyController::configure(std::uint32_t sample_rate, std::uint32_t target_frames) {
    sample_rate_ = sample_rate;
    target_ = target_frames;
    reset();
}

void LatencyController::reset() {
    smoothed_.reset();
    correction_ppm_ = 0;
}

double LatencyController::update(std::optional<double> latency_frames, double seconds) {
    if (!latency_frames || !std::isfinite(*latency_frames)) return correction_ppm_;
    if (!smoothed_) {
        smoothed_ = *latency_frames;
    } else {
        const double weight = 1 - std::exp(-std::max(seconds, 0.0) / kSmoothingSeconds);
        *smoothed_ += (*latency_frames - *smoothed_) * weight;
    }
    // Latency too high: the virtual device runs slower, so that less is waiting in the ring.
    const double frames_per_second = (target_ - *smoothed_) / kCorrectionSeconds;
    correction_ppm_ = std::clamp(frames_per_second / sample_rate_ * 1e6, -kLimitPpm, kLimitPpm);
    return correction_ppm_;
}

}  // namespace vspk
