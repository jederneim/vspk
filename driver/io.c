// SPDX-License-Identifier: BSL-1.0
#include "io.h"

#include <math.h>
#include <sched.h>
#include <string.h>

// If the HAL's sample time and host time of a block disagree by more than this, the HAL counts
// samples from another origin than the driver's clock.
#define ORIGIN_TOLERANCE_SECONDS 0.005

// ------------------------------------------------------------------------------------------------
// Clock

void vspk_clock_start(vspk_clock *c, double rate, uint64_t now, double request) {
    c->rate = rate;
    c->nominal = c->ticks_per_second / rate;
    c->ticks_per_frame = request > 0 ? request : c->nominal;
    c->sample = 0;
    c->host = now;
    c->host_fraction = 0;
}

bool vspk_clock_advance(vspk_clock *c, uint64_t now, double request) {
    const double period = VSPK_ZERO_TIME_STAMP_PERIOD * c->ticks_per_frame;
    if (now <= c->host || !(period > 0)) return false;
    // More than one only if nobody has asked for a while.
    const double periods = floor(((double)(now - c->host) - c->host_fraction) / period);
    if (!(periods >= 1)) return false;
    const double ticks = periods * period + c->host_fraction;
    c->sample += (int64_t)periods * VSPK_ZERO_TIME_STAMP_PERIOD;
    c->host += (uint64_t)ticks;
    c->host_fraction = ticks - floor(ticks);

    const double limit = c->nominal * (VSPK_CLOCK_MAX_STEP_PPM * 1e-6);
    const double step = (request > 0 ? request : c->nominal) - c->ticks_per_frame;
    c->ticks_per_frame += fmax(-limit, fmin(limit, step));
    return true;
}

// ------------------------------------------------------------------------------------------------
// Flags that say who may change a part of the state. A realtime thread only tries. The control
// thread may wait for it: the holder is in the middle of a few instructions, or of one block.

static bool try_enter(bool *busy) { return !__atomic_exchange_n(busy, true, __ATOMIC_ACQUIRE); }
static void enter(bool *busy) {
    while (!try_enter(busy)) sched_yield();
}
static void leave(bool *busy) { __atomic_store_n(busy, false, __ATOMIC_RELEASE); }

// ------------------------------------------------------------------------------------------------
// The last zero time stamp, readable at any time without waiting. Its writer may be suspended in
// the middle, so it writes to the next of several places. A reader would have to be suspended for
// seven time stamps to see a place change, and then notices.

static void publish_pair(vspk_io *io) {
    const uint64_t count = io->pair_count;
    uint64_t *place = io->pairs[count % VSPK_CLOCK_PAIRS];
    vspk_store_u64(&place[0], (uint64_t)io->clock.sample);
    vspk_store_u64(&place[1], io->clock.host);
    vspk_store_u64(&place[2], vspk_f64_bits(io->clock.ticks_per_frame));
    vspk_store_release_u64(&io->pair_count, count + 1);
}

// Returns false if IO has never started.
static bool last_pair(const vspk_io *io, vspk_clock_pair *pair) {
    for (int i = 0; i < VSPK_RECORD_TRIES; i++) {
        const uint64_t count = vspk_load_acquire_u64(&io->pair_count);
        if (count == 0) return false;
        const uint64_t *place = io->pairs[(count - 1) % VSPK_CLOCK_PAIRS];
        pair->sample = (int64_t)vspk_load_u64(&place[0]);
        pair->host = vspk_load_u64(&place[1]);
        pair->ticks_per_frame = vspk_bits_f64(vspk_load_u64(&place[2]));
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (vspk_load_u64(&io->pair_count) - count < VSPK_CLOCK_PAIRS - 1) return true;
    }
    return false;
}

// Sample time presented at a host time, relative to the pair's sample.
static double frames_since(const vspk_clock_pair *pair, uint64_t host) {
    return (double)(int64_t)(host - pair->host) / pair->ticks_per_frame;
}

// Release order: a reader that sees IO running also sees the time line stored before it, and does not
// take the end of the last sound for late frames of a running one.
static void store_io_running(vspk_link *link, uint32_t running) {
    __atomic_store_n(&link->shared->driver.io_running, running, __ATOMIC_RELEASE);
}

// ------------------------------------------------------------------------------------------------
// The link

vspk_link *vspk_io_acquire_link(vspk_io *io) {
    // In this order, and with sequential consistency: whoever still gets the old link is seen by
    // the thread that replaced it.
    __atomic_fetch_add(&io->use_count, 1, __ATOMIC_SEQ_CST);
    return __atomic_load_n(&io->link, __ATOMIC_SEQ_CST);
}

void vspk_io_release_link(vspk_io *io) {
    __atomic_fetch_sub(&io->use_count, 1, __ATOMIC_SEQ_CST);
}

bool vspk_io_drained(const vspk_io *io) {
    return __atomic_load_n(&io->use_count, __ATOMIC_SEQ_CST) == 0;
}

void vspk_link_init(vspk_link *link, uint64_t now) {
    vspk_shared *s = link->shared;
    vspk_store_u32(&s->driver.io_running, 0);
    vspk_record_writer_init(&link->timeline_writer, now);
    memset(&link->timeline, 0, sizeof link->timeline);
    vspk_timeline_store(s, &link->timeline_writer, &link->timeline);
    link->start_pending = false;
    link->rate_request_counter = (uint32_t)now;
    vspk_store_u64(&s->driver.rate_request, vspk_rate_request_pack(0, link->rate_request_counter));
    // Silent until the volume is published.
    vspk_store_u32(&s->driver.volume_gain, vspk_f32_bits(0));
    vspk_store_u32(&s->driver.muted, 1);
    link->cycles = link->gap_frames = link->dropped_frames = 0;
    vspk_store_u64(&s->driver.io_cycles, 0);
    vspk_store_u64(&s->driver.gap_frames, 0);
    vspk_store_u64(&s->driver.dropped_frames, 0);
    vspk_ring_writer_init(s, &link->ring, now);
    link->write_busy = false;
    link->position_of_zero = link->ring.end;
    link->host_offset = 0;
    link->first_write = true;
}

vspk_link *vspk_io_replace_link(vspk_io *io, vspk_link *link, bool running, uint64_t now) {
    vspk_clock_pair pair;
    if (link && running && last_pair(io, &pair)) {
        // The new start begins now. Blocks are written ahead of the time they are presented, so the
        // first one lies after it.
        link->timeline.start_sample = pair.sample + vspk_round_i64(frames_since(&pair, now));
        link->timeline.start_position = link->ring.end;
        link->position_of_zero = link->ring.end - (uint64_t)link->timeline.start_sample;
        link->start_pending = true;
        store_io_running(link, 1);
    }
    return __atomic_exchange_n(&io->link, link, __ATOMIC_SEQ_CST);
}

// ------------------------------------------------------------------------------------------------
// Time line

// The router's clock request, 0 if there is no valid one.
static double clock_request(const vspk_io *io, const vspk_link *link, double nominal,
                            uint64_t now) {
    double request = 0;
    if (link) {
        const uint64_t max_age = (uint64_t)(io->clock.ticks_per_second * VSPK_CLOCK_STALE_SECONDS);
        vspk_clock_request_load(link->shared, now, max_age, nominal, &request);
    }
    return request;
}

static uint64_t next_start(vspk_io *io, uint64_t now) {
    io->last_start = now > io->last_start ? now : io->last_start + 1;
    return io->last_start;
}

static void publish_timeline(const vspk_io *io, vspk_link *link) {
    link->timeline.anchor_sample = io->clock.sample;
    link->timeline.anchor_host = io->clock.host;
    link->timeline.host_ticks_per_frame = io->clock.ticks_per_frame;
    vspk_timeline_store(link->shared, &link->timeline_writer, &link->timeline);
}

void vspk_io_init(vspk_io *io, double ticks_per_second) {
    memset(io, 0, sizeof *io);
    io->clock.ticks_per_second = ticks_per_second;
}

void vspk_io_start(vspk_io *io, double rate, uint64_t now) {
    vspk_link *link = vspk_io_acquire_link(io);
    enter(&io->clock_busy);
    if (link) enter(&link->write_busy);
    vspk_clock_start(&io->clock, rate, now,
                     clock_request(io, link, io->clock.ticks_per_second / rate, now));
    publish_pair(io);
    if (link) {
        link->position_of_zero = link->ring.end;
        link->host_offset = 0;
        link->largest_error = 0;
        link->first_write = true;
        link->start_pending = false;
        link->timeline.start = next_start(io, now);
        link->timeline.sample_rate = rate;
        link->timeline.start_sample = 0;
        link->timeline.start_position = link->ring.end;
        publish_timeline(io, link);
        store_io_running(link, 1);
        leave(&link->write_busy);
    }
    leave(&io->clock_busy);
    vspk_io_release_link(io);
}

void vspk_io_stop(vspk_io *io) {
    vspk_link *link = vspk_io_acquire_link(io);
    if (link) store_io_running(link, 0);
    vspk_io_release_link(io);
}

vspk_io_statistics vspk_io_read_statistics(vspk_io *io) {
    vspk_io_statistics result = {0};
    vspk_link *link = vspk_io_acquire_link(io);
    if (link) {
        enter(&link->write_busy);
        result = (vspk_io_statistics){link->cycles, link->gap_frames, link->dropped_frames,
                                      link->host_offset, link->largest_error};
        leave(&link->write_busy);
    }
    vspk_io_release_link(io);
    return result;
}

void vspk_io_publish_volume(vspk_io *io, float gain, bool muted) {
    vspk_link *link = vspk_io_acquire_link(io);
    if (link) {
        vspk_store_u32(&link->shared->driver.volume_gain, vspk_f32_bits(gain));
        vspk_store_u32(&link->shared->driver.muted, muted);
    }
    vspk_io_release_link(io);
}

// ------------------------------------------------------------------------------------------------
// Realtime

vspk_clock_pair vspk_io_zero_time_stamp(vspk_io *io, uint64_t now) {
    vspk_link *link = vspk_io_acquire_link(io);
    // Whoever does not get the clock returns the last pair.
    if (try_enter(&io->clock_busy)) {
        const bool moved = vspk_clock_advance(
            &io->clock, now, clock_request(io, link, io->clock.nominal, now));
        if (moved) publish_pair(io);
        if (link && link->start_pending) {
            link->start_pending = false;
            link->timeline.start = next_start(io, now);
            link->timeline.sample_rate = io->clock.rate;
            publish_timeline(io, link);
        } else if (link && moved && link->timeline.start != 0) {
            publish_timeline(io, link);
        }
        leave(&io->clock_busy);
    }
    vspk_io_release_link(io);

    vspk_clock_pair pair;
    if (!last_pair(io, &pair)) pair = (vspk_clock_pair){.sample = 0, .host = now};
    return pair;
}

static void write_block(vspk_io *io, vspk_link *link, double sample_time, uint64_t host_time,
                        const float *frames, uint32_t frame_count) {
    vspk_clock_pair pair;
    uint64_t position = link->ring.end;  // if nothing is known about the time
    const bool sample_known = fabs(sample_time) < 0x1p52;  // false for NaN
    if (host_time != 0 && last_pair(io, &pair)) {
        const double by_host = (double)pair.sample + frames_since(&pair, host_time);
        if (!sample_known) {
            position = link->position_of_zero + (uint64_t)vspk_round_i64(by_host);
        } else {
            const double tolerance =
                ORIGIN_TOLERANCE_SECONDS * io->clock.ticks_per_second / pair.ticks_per_frame;
            const double error = sample_time - (double)link->host_offset - by_host;
            if (fabs(error) > tolerance)
                link->host_offset = vspk_round_i64(sample_time - by_host);
            else
                link->largest_error = fmax(link->largest_error, fabs(error));
        }
    }
    if (sample_known)
        position = link->position_of_zero +
                   (uint64_t)(vspk_round_i64(sample_time) - link->host_offset);

    const vspk_ring_write_result result =
        vspk_ring_write(link->shared, &link->ring, position, frames, frame_count);
    // The silence before the first block is not the client's fault (F-23).
    if (!link->first_write) {
        link->gap_frames += result.gap;
        link->dropped_frames += result.dropped;
    }
    link->first_write = false;
    link->cycles++;
    vspk_store_u64(&link->shared->driver.io_cycles, link->cycles);
    vspk_store_u64(&link->shared->driver.gap_frames, link->gap_frames);
    vspk_store_u64(&link->shared->driver.dropped_frames, link->dropped_frames);
}

void vspk_io_write(vspk_io *io, double sample_time, uint64_t host_time, const float *frames,
                   uint32_t frame_count) {
    vspk_link *link = vspk_io_acquire_link(io);
    // It is only ever busy here if IO starts again at this moment; then the block is dropped.
    if (link && frame_count <= VSPK_RING_FRAMES && try_enter(&link->write_busy)) {
        write_block(io, link, sample_time, host_time, frames, frame_count);
        leave(&link->write_busy);
    }
    vspk_io_release_link(io);
}
