// SPDX-License-Identifier: BSL-1.0
#include "monitor.h"

#include <algorithm>

#include "host_clock.h"
#include "wrap.h"

namespace vspk {

Monitor::Monitor(const vspk_attachment &attachment)
    : attachment_(attachment),
      position_(vspk_load_acquire_u64(&attachment.shared->positions.write_end)) {
    vspk_timeline t;
    if (vspk_timeline_load(attachment.shared, &t) == VSPK_LOAD_OK)
        rate_ = static_cast<std::uint32_t>(t.sample_rate);
}

bool Monitor::broker_lives() {
    while (!gone_) {
        const vspk_client_event event = vspk_client_wait(&attachment_, 0);
        if (event == VSPK_EVENT_NONE) break;
        gone_ = event != VSPK_EVENT_NOTIFY;
    }
    return !gone_;
}

bool Monitor::status(vspk_system_status *out) {
    if (!broker_lives()) return false;
    const vspk_shared *const s = attachment_.shared;
    vspk_system_status r{};
    r.size = sizeof r;
    vspk_config config{};
    // The router's, or what the broker has saved if that one is unusable.
    if (vspk_config_load(s, &config) || vspk_saved_config_load(s, &config)) {
        r.configured = config.configured != 0;
        static_assert(VSPK_API_MAX_RATES == VSPK_MAX_RATES);
        std::copy(config.rates, config.rates + config.rate_count, r.rates);
        r.rate_count = config.rate_count;
        r.sample_rate = config.output_rate;
        r.reported_latency_frames = config.latency_frames;
    }
    r.protocol_version = vspk_load_u32(&s->broker.protocol_version);
    r.driver_pid = vspk_client_pid(vspk_load_u64(&s->broker.driver));
    r.router_pid = vspk_client_pid(vspk_load_u64(&s->broker.router));
    r.monitors = vspk_load_u32(&s->broker.monitor_count);
    if (r.driver_pid != 0) {
        r.io_running = vspk_load_u32(&s->driver.io_running) != 0;
        r.volume_gain = vspk_volume_load(s);
        r.muted = vspk_load_u32(&s->driver.muted) != 0;
        vspk_timeline t;
        if (vspk_timeline_load(s, &t) == VSPK_LOAD_OK) {
            r.virtual_rate = t.sample_rate;
            r.clock_ppm =
                (host_ticks_per_second() / (t.sample_rate * t.host_ticks_per_frame) - 1) * 1e6;
        }
    }
    if (r.router_pid != 0) {
        const vspk_router_block &router = s->router;
        r.mode = static_cast<vspk_mode>(std::min(vspk_load_u32(&router.mode), 2u));
        r.state = static_cast<vspk_state>(std::min(vspk_load_u32(&router.output_state), 3u));
        r.target_latency_frames = vspk_load_u32(&router.target_latency_frames);
        r.latency_frames = vspk_bits_f32(vspk_load_u32(&router.measured_latency_frames));
        r.late_frames = vspk_load_u64(&router.late_frames);
        r.lost_frames = vspk_load_u64(&router.lost_frames);
        r.skipped_frames = vspk_load_u64(&router.skipped_frames);
        r.clipped_samples = vspk_load_u64(&router.clipped_samples);
        r.output_restarts = vspk_load_u64(&router.output_restarts);
    }
    *out = r;
    return true;
}

bool Monitor::read(float *audio, std::size_t max_frames, std::size_t *frames, std::uint32_t *rate,
                   std::uint64_t *lost) {
    *frames = 0;
    std::uint64_t overwritten = 0;
    const vspk_shared *const s = attachment_.shared;
    constexpr std::int64_t kRing = VSPK_RING_FRAMES;
    // In this order: the time line of every frame below `end` has been published.
    std::uint64_t end = vspk_load_acquire_u64(&s->positions.write_end);
    vspk_timeline t;
    const vspk_load_result result = vspk_timeline_load(s, &t);
    if (result == VSPK_LOAD_NONE) {
        // No driver, or one that has just reset its fields: nothing below `end` is a sound.
        position_ = end;
    } else if (result == VSPK_LOAD_OK) {
        const auto next_rate = static_cast<std::uint32_t>(t.sample_rate);
        const std::int64_t ahead = distance(t.start_position, position_);
        // A new driver begins far ahead; nothing was written in between.
        if (ahead > kRing) position_ = t.start_position;
        if (ahead <= 0 || ahead > kRing || rate_ == 0 || next_rate == rate_) rate_ = next_rate;
        else if (distance(end, t.start_position) > 0) end = t.start_position;  // the old rate first
    }
    if (rate_ == 0) position_ = end;  // never without a rate
    if (const std::int64_t behind = distance(end, position_) - kRing; behind > 0) {
        overwritten = static_cast<std::uint64_t>(behind);
        position_ += overwritten;
    }
    if (const std::int64_t available = distance(end, position_); available > 0) {
        const auto count = static_cast<std::uint32_t>(
            std::min<std::uint64_t>(static_cast<std::uint64_t>(available), max_frames));
        overwritten += vspk_ring_read(s, position_, audio, count).lost;
        position_ += count;
        *frames = count;
    }
    *rate = rate_;
    if (lost) *lost = overwritten;
    return broker_lives();
}

}  // namespace vspk
