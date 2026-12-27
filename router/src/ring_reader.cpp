// SPDX-License-Identifier: BSL-1.0
#include "ring_reader.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "wrap.h"

namespace vspk {
namespace {

// The driver stays within VSPK_CLOCK_MAX_PPM of the nominal rate.
constexpr double kMaxRatePpm = 2 * VSPK_CLOCK_MAX_PPM;

// Implausible latencies in a row before the sound is placed again.
constexpr int kImplausibleCallbacks = 3;

// Nothing passes over this much at once (more than 3 h at any rate). Positions that say so are
// nonsense, and must not make a counter wrap.
constexpr std::int64_t kMaxCount = std::int64_t{1} << 32;

}  // namespace

void RingReader::configure(const Config &config) {
    const RingReader old = *this;
    *this = RingReader();
    counters_ = old.counters_;
    placement_ = old.placement_;
    spare_frames_ = old.spare_frames_;
    if (config.shared == old.config_.shared) {
        // To count what is missed if the same sound goes on.
        placed_start_ = old.placed_start_;
        position_ = old.position_;
        // And to tell a replaced driver's time line.
        owner_ = old.owner_;
        known_start_ = old.known_start_;
        stale_start_ = old.stale_start_;
    }
    config_ = config;
    nominal_ticks_per_frame_ =
        config.sample_rate > 0 ? config.ticks_per_second / config.sample_rate : 0;
    line_.configure(config.sample_rate, config.ticks_per_second);
}

bool RingReader::latency(double &frames) const VSPK_REALTIME {
    if (has_latency_) frames = latency_;
    return has_latency_;
}

bool RingReader::plausible(double ticks_per_frame) const VSPK_REALTIME {
    return std::fabs(ticks_per_frame - nominal_ticks_per_frame_) <=
           nominal_ticks_per_frame_ * (kMaxRatePpm * 1e-6);
}

bool RingReader::usable(const vspk_timeline &t) const VSPK_REALTIME {
    return std::fabs(t.sample_rate - config_.sample_rate) < 0.5 &&
           plausible(t.host_ticks_per_frame);
}

void RingReader::update_time_line() VSPK_REALTIME {
    // Before the time line: IO that starts from here on must not be taken for the last sound's.
    // Pairs with the driver storing io_running with release order after the new record.
    io_running_ = vspk_load_u32(&config_.shared->driver.io_running) != 0;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);

    vspk_timeline t;
    const vspk_load_result result = vspk_timeline_load(config_.shared, &t);
    // After the time line: whoever sees a new driver's time line also sees that it is attached.
    const std::uint64_t client = vspk_load_acquire_u64(&config_.shared->broker.driver);

    has_driver_ = client != 0;
    if (!has_driver_ || result == VSPK_LOAD_NONE) {
        has_time_line_ = false;
        return;
    }
    if (client != owner_) {
        has_tail_ = false;  // the new driver's positions begin elsewhere
        placed_ = false;
        // Until the new driver has reset its fields, they are those of the old one.
        stale_start_ = known_start_;
        owner_ = client;
        has_time_line_ = false;
    }
    if (result == VSPK_LOAD_BUSY) return;  // the last one still holds
    known_start_ = t.start;
    has_time_line_ = t.start != stale_start_;
    time_line_ = t;
}

// Frames in [from, to) that belong to the placed sound and have been written.
std::uint64_t RingReader::written_between(std::uint64_t from,
                                          std::uint64_t to) const VSPK_REALTIME {
    const std::uint64_t end = vspk_load_acquire_u64(&config_.shared->positions.write_end);
    if (distance(from, start_position_) < 0) from = start_position_;
    if (distance(to, end) > 0) to = end;
    const std::int64_t count = distance(to, from);
    return count > 0 && count < kMaxCount ? to - from : 0;
}

void RingReader::place(std::uint64_t host) VSPK_REALTIME {
    const double due = vspk_timeline_frames_since_anchor(&time_line_, host) - config_.target_frames;
    const std::int64_t sample = advanced(time_line_.anchor_sample, vspk_round_i64(due));
    const std::uint64_t position = vspk_timeline_position(&time_line_, sample);
    const std::uint64_t old_position = position_;
    const std::int64_t spare = distance(time_line_.start_position, position);

    placed_ = spare <= static_cast<std::int64_t>(VSPK_RING_FRAMES);
    if (!placed_) return;

    const bool again = placed_start_ == time_line_.start;
    const vspk_shared *s = config_.shared;
    // Nothing is left to play of a sound that has ended before the output got to it.
    placed_ = io_running_ ||
              distance(position, vspk_load_acquire_u64(&s->positions.write_end)) < 0;
    if (!placed_) {
        if (again) {
            start_position_ = time_line_.start_position;
            counters_.missed += written_between(old_position, position);
            position_ = position;
        }
        return;
    }
    position_ = position;
    start_position_ = time_line_.start_position;
    placed_start_ = time_line_.start;
    placement_++;
    implausible_ = 0;
    least_ahead_ = kNothingRead;

    if (again) {
        counters_.missed += written_between(old_position, position);
        return;
    }
    spare_frames_ = spare;
    const std::uint64_t begin = vspk_load_u64(&s->positions.write_begin);
    const std::uint64_t oldest = begin > VSPK_RING_FRAMES ? begin - VSPK_RING_FRAMES : 0;
    counters_.skipped += written_between(std::max(oldest, start_position_), position);
}

// The sound that is placed gives way to a new one. What it still has to play goes on as before, until the
// new one begins.
void RingReader::keep_tail(std::int64_t skipped) VSPK_REALTIME {
    // Not begun itself: what was kept for it still holds, and its own frames go.
    if (distance(position_, start_position_) < 0) {
        tail_position_ += static_cast<std::uint64_t>(skipped);
        return;
    }
    tail_position_ = position_ + static_cast<std::uint64_t>(skipped);
    tail_end_ = time_line_.start_position;
    has_tail_ = true;
}

std::uint32_t RingReader::read_tail(float *dst, std::uint32_t frames) VSPK_REALTIME {
    const std::int64_t left = has_tail_ ? distance(tail_end_, tail_position_) : 0;
    if (left <= 0 || left > static_cast<std::int64_t>(VSPK_RING_FRAMES)) {
        has_tail_ = false;
        return 0;
    }
    const auto count = static_cast<std::uint32_t>(std::min<std::int64_t>(left, frames));
    counters_.lost += vspk_ring_read(config_.shared, tail_position_, dst, count).lost;
    tail_position_ += count;
    return count;
}

void RingReader::measure(std::uint64_t host) VSPK_REALTIME {
    const std::int64_t sample = vspk_timeline_sample(&time_line_, position_);
    const auto ticks =
        static_cast<double>(distance(host, vspk_timeline_host_time(&time_line_, sample)));
    latency_ = ticks / time_line_.host_ticks_per_frame;
    has_latency_ = latency_ > 0 && latency_ < 2.0 * config_.target_frames;
}

void RingReader::begin(const OutputTime &time, double output_ticks_per_frame) VSPK_REALTIME {
    has_latency_ = false;
    if (!config_.shared) return;
    update_time_line();
    const bool can_play = has_time_line_ && usable(time_line_);
    const bool was_placed = placed_;
    if (!can_play || placed_start_ != time_line_.start) placed_ = false;

    const bool exact = plausible(output_ticks_per_frame);
    const double ticks_per_frame = exact      ? output_ticks_per_frame
                                   : can_play ? time_line_.host_ticks_per_frame
                                              : nominal_ticks_per_frame_;
    const OutputLine::Result output = line_.update(time, ticks_per_frame, exact);
    if (!can_play || output.step == OutputLine::Step::kBroken) {
        has_tail_ = false;
    } else if (was_placed && !placed_) {
        keep_tail(output.skipped);
    } else if (has_tail_) {
        tail_position_ += static_cast<std::uint64_t>(output.skipped);
    }
    if (!can_play || !line_.known()) return;

    if (!placed_ || output.step == OutputLine::Step::kBroken) {
        place(line_.host(ticks_per_frame));
    } else if (output.skipped > 0) {
        const std::uint64_t position = position_ + static_cast<std::uint64_t>(output.skipped);
        counters_.missed += written_between(position_, position);
        position_ = position;
    }
    if (!placed_ || output.step == OutputLine::Step::kNone) return;
    measure(time.host);
    if (has_latency_) {
        implausible_ = 0;
    } else if (++implausible_ >= kImplausibleCallbacks) {
        // Smaller steps of the output have added up to more than the target: the correction would
        // take minutes, and has nothing to go by. The smoothed line still lags behind the step.
        line_.begin_again(time.host);
        place(line_.host(ticks_per_frame));
    }
}

void RingReader::read(float *dst, std::uint32_t frames) VSPK_REALTIME {
    line_.advance(frames);
    std::uint32_t silent = frames;
    if (placed_) {
        const std::int64_t ahead = distance(start_position_, position_);
        silent = static_cast<std::uint32_t>(std::clamp<std::int64_t>(ahead, 0, frames));
        position_ += silent;
    }
    const std::uint32_t tail = placed_ && silent > 0 ? read_tail(dst, silent) : 0;
    std::memset(dst + std::size_t{tail} * VSPK_CHANNELS, 0,
                std::size_t{silent - tail} * VSPK_CHANNELS * sizeof *dst);
    if (silent == frames) return;

    const vspk_shared *s = config_.shared;
    const std::uint32_t rest = frames - silent;
    // Before the read, so that a first cycle that comes meanwhile does not make padding late.
    const std::uint64_t end = vspk_load_acquire_u64(&s->positions.write_end);
    const bool begun = distance(end, start_position_) > 0;
    const vspk_ring_read_result result =
        vspk_ring_read(s, position_, dst + std::size_t{silent} * VSPK_CHANNELS, rest);
    position_ += rest;
    counters_.lost += result.lost;
    if (!begun || !io_running_) return;
    counters_.late += result.late;
    least_ahead_ = std::min(least_ahead_, distance(end, position_));
}

}  // namespace vspk
