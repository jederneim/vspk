// SPDX-License-Identifier: BSL-1.0
//
// The part of the driver that runs on realtime threads: the clock, the ring writer and the use of
// the shared memory while another thread replaces it (docs/SPEC.md 3.2, 3.4, 3.5, 4). Knows
// nothing of coreaudiod, and gets the host time from its caller, so that tests can drive it.
//
// vspk_io_zero_time_stamp and vspk_io_write are realtime-safe: they do not wait, allocate or call
// the system. All other functions are called with the driver's state lock held, one at a time.

#ifndef VSPK_DRIVER_IO_H
#define VSPK_DRIVER_IO_H

#include <stdbool.h>
#include <stdint.h>

#include "vspk/client.h"
#include "vspk/protocol.h"

#define VSPK_ZERO_TIME_STAMP_PERIOD 16384u  // frames
#define VSPK_CLOCK_MAX_STEP_PPM     2.0     // largest change of the clock per period (F-19)

// ---- Clock

typedef struct {
    double ticks_per_second;  // host ticks
    double rate;              // nominal, Hz
    double nominal;           // host ticks per frame at the nominal rate
    double ticks_per_frame;   // in use
    int64_t sample;           // the last zero time stamp
    uint64_t host;
    double host_fraction;     // of a tick, 0 to 1
} vspk_clock;

// Sample 0 is presented at `now`. `request` is the router's, 0 if there is no valid one.
void vspk_clock_start(vspk_clock *c, double rate, uint64_t now, double request);

// Moves on to the last period that has begun. Returns whether that is a new one; only then the
// clock takes a step towards the request, or towards the nominal rate if that is 0.
bool vspk_clock_advance(vspk_clock *c, uint64_t now, double request);

// ---- Shared memory in use

typedef struct {
    int64_t sample;
    uint64_t host;
    double ticks_per_frame;
} vspk_clock_pair;

// One attachment and what the driver remembers about it. The driver never reads its own fields
// back from the shared memory.
typedef struct {
    vspk_attachment attachment;
    vspk_shared *shared;
    uint64_t number;  // tells attachments apart
    uint32_t rate_request_counter;

    // Belongs to whoever holds vspk_io.clock_busy:
    vspk_record_writer timeline_writer;
    vspk_timeline timeline;
    bool start_pending;  // publish the running time line as a new start

    // Belongs to whoever holds write_busy:
    bool write_busy;
    vspk_ring_writer ring;
    uint64_t position_of_zero;  // ring position of sample time 0, modulo 2^64
    int64_t host_offset;        // what the HAL's sample time is ahead of the clock's
    bool first_write;           // of a start
    uint64_t cycles, gap_frames, dropped_frames;
    double largest_error;  // frames between the HAL's sample time and host time
} vspk_link;

typedef struct {
    uint64_t cycles, gap_frames, dropped_frames;
    int64_t host_offset;
    double largest_error;
} vspk_io_statistics;

#define VSPK_CLOCK_PAIRS 8u

typedef struct {
    vspk_link *link;     // null while there is no memory
    uint32_t use_count;  // threads that may be using the link

    bool clock_busy;
    vspk_clock clock;           // belongs to whoever holds clock_busy
    uint64_t last_start;        // likewise
    uint64_t pair_count;        // pairs published so far
    uint64_t pairs[VSPK_CLOCK_PAIRS][3];
} vspk_io;

void vspk_io_init(vspk_io *io, double ticks_per_second);

// Prepares freshly attached memory: resets every field of the driver, whatever is in it. Takes a
// while (clears the ring) and needs no lock.
void vspk_link_init(vspk_link *link, uint64_t now);

// Puts the link in use, or null for none, and returns the old one. While IO runs, the next zero
// time stamp publishes the time line in the new memory.
vspk_link *vspk_io_replace_link(vspk_io *io, vspk_link *link, bool running, uint64_t now);

// Whether no thread can be using a link that has been replaced. Wait for it before giving up the
// memory. Needs no lock.
bool vspk_io_drained(const vspk_io *io);

// Every access to the shared memory happens between these two. acquire may return null; release is
// necessary in any case.
vspk_link *vspk_io_acquire_link(vspk_io *io);
void vspk_io_release_link(vspk_io *io);

// IO starts from idle, or the nominal rate has changed: begins a new time line at sample 0.
void vspk_io_start(vspk_io *io, double rate, uint64_t now);
void vspk_io_stop(vspk_io *io);

// Of the link in use, since it was attached; the last two since the start. For the log.
vspk_io_statistics vspk_io_read_statistics(vspk_io *io);

void vspk_io_publish_volume(vspk_io *io, float gain, bool muted);

// ---- Realtime

// `now` must be the current host time.
vspk_clock_pair vspk_io_zero_time_stamp(vspk_io *io, uint64_t now);

// The time a block is to be presented. NaN = unknown sample time, 0 = unknown host time.
void vspk_io_write(vspk_io *io, double sample_time, uint64_t host_time, const float *frames,
                   uint32_t frame_count);

#endif
