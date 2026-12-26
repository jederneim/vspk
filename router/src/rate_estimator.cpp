// SPDX-License-Identifier: BSL-1.0
#include "rate_estimator.h"

#include <cmath>

namespace vspk {
namespace {

constexpr double kMinSpacingSeconds = 0.5;
constexpr double kBreakSeconds = 0.002;
constexpr std::size_t kUsablePoints = 20;  // in case there were pauses between the time stamps

}  // namespace

double RateEstimator::seconds_between(std::uint64_t from, std::uint64_t to) const {
    return static_cast<double>(static_cast<std::int64_t>(to - from)) / ticks_per_second_;
}

void RateEstimator::reset(std::uint32_t nominal_rate) {
    nominal_rate_ = nominal_rate;
    first_ = 0;
    count_ = 0;
}

void RateEstimator::add(double sample, std::uint64_t host) {
    if (count_ > 0) {
        const Point &last = points_[(first_ + count_ - 1) % points_.size()];
        const double elapsed = seconds_between(last.host, host);
        if (elapsed >= 0 && elapsed < kMinSpacingSeconds) return;
        const double error = (sample - last.sample) / nominal_rate_ - elapsed;
        // Written so that NaN starts over too. Time apart from jitter: the real offset.
        if (!(elapsed > 0 && std::fabs(error) <= kBreakSeconds + elapsed * 500e-6)) count_ = 0;
    }
    if (!std::isfinite(sample)) return;
    while (count_ > 0 && (count_ == points_.size() ||
                          seconds_between(points_[first_].host, host) > kWindowSeconds)) {
        first_ = (first_ + 1) % points_.size();
        count_--;
    }
    points_[(first_ + count_) % points_.size()] = {sample, host};
    count_++;
}

double RateEstimator::seconds() const {
    if (count_ == 0) return 0;
    const Point &last = points_[(first_ + count_ - 1) % points_.size()];
    return seconds_between(points_[first_].host, last.host);
}

std::optional<double> RateEstimator::offset_ppm() const {
    if (count_ < kUsablePoints || seconds() < kUsableSeconds) return std::nullopt;
    // Fit the deviation from the nominal rate rather than the sample time, which is much larger.
    const Point &origin = points_[first_];
    const auto n = static_cast<double>(count_);
    double sum_x = 0, sum_y = 0, sum_xx = 0, sum_xy = 0;
    for (std::size_t i = 0; i < count_; i++) {
        const Point &p = points_[(first_ + i) % points_.size()];
        const double x = seconds_between(origin.host, p.host);
        const double y = (p.sample - origin.sample) / nominal_rate_ - x;
        sum_x += x;
        sum_y += y;
        sum_xx += x * x;
        sum_xy += x * y;
    }
    return (n * sum_xy - sum_x * sum_y) / (n * sum_xx - sum_x * sum_x) * 1e6;
}

}  // namespace vspk
