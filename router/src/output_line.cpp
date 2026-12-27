// SPDX-License-Identifier: BSL-1.0
#include "output_line.h"

#include <algorithm>
#include <cmath>

#include "vspk/protocol.h"
#include "wrap.h"

namespace vspk {

void OutputLine::configure(double sample_rate, double ticks_per_second) {
    *this = OutputLine();
    sample_rate_ = sample_rate;
    ticks_per_second_ = ticks_per_second;
}

void OutputLine::restart(std::int64_t sample, std::uint64_t host) VSPK_REALTIME {
    next_sample_ = sample_ = sample;
    host_ = host;
    fraction_ = 0;
    count_ = 1;
    deviations_ = 0;
}

OutputLine::Result OutputLine::update(const OutputTime &time, double ticks_per_frame,
                                      bool exact) VSPK_REALTIME {
    // Written so that NaN fails.
    if (!time.sample_valid || !time.host_valid || !(std::fabs(time.sample) < 0x1p62))
        return {Step::kNone, 0};
    const std::int64_t sample = vspk_round_i64(time.sample);
    if (count_ == 0) {
        restart(sample, time.host);
        return {Step::kBroken, 0};
    }
    const std::int64_t skipped = distance(sample, next_sample_);
    const auto frames = static_cast<double>(distance(sample, sample_));
    const double step = frames * ticks_per_frame + fraction_;
    const double error = static_cast<double>(distance(time.host, host_)) - step;

    if (skipped < 0 || std::fabs(error) > kBreakSeconds * ticks_per_second_) {
        if (skipped == 0 && ++deviations_ < kBreakCallbacks) return {Step::kNone, 0};
        restart(sample, time.host);
        return {Step::kBroken, 0};
    }
    deviations_ = 0;
    count_ = std::min(count_ + 1, 1000000u);
    // The mean at first, then an exponential one.
    const double seconds = exact ? kSmoothingSeconds : kRoughSmoothingSeconds;
    const double weight =
        std::min(1.0, std::max(1.0 / count_, frames / (seconds * sample_rate_)));
    next_sample_ = sample_ = sample;
    const double moved = step + error * weight;
    const double whole = std::floor(moved);
    host_ += static_cast<std::uint64_t>(vspk_round_i64(whole));
    fraction_ = moved - whole;
    return {Step::kFollowed, skipped};
}

void OutputLine::advance(std::uint32_t frames) VSPK_REALTIME {
    next_sample_ = advanced(next_sample_, frames);
}

std::uint64_t OutputLine::host(double ticks_per_frame) const VSPK_REALTIME {
    const auto frames = static_cast<double>(distance(next_sample_, sample_));
    return host_ + static_cast<std::uint64_t>(vspk_round_i64(frames * ticks_per_frame + fraction_));
}

}  // namespace vspk
