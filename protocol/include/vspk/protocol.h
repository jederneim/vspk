// SPDX-License-Identifier: BSL-1.0
//
// Layout of the memory shared by the broker, the driver and the router (docs/SPEC.md 3.4), and
// the functions that access it. Header-only, for C17 and C++20.
//
// Rules:
// - Every field has exactly one writer: the process whose block it is in. Each block starts on
//   its own cache line.
// - All access goes through the functions below. They use the compiler's __atomic operations,
//   which C and C++ share, so the struct members have plain types.
// - Nothing here waits, allocates or calls the system. The longest operation is clearing the ring
//   (1 MB), in vspk_ring_writer_init and after a gap of a whole ring.
// - A writer keeps its own state (sequence numbers, ring position) in private memory and never
//   reads it back, so another process cannot corrupt it.

#ifndef VSPK_PROTOCOL_H
#define VSPK_PROTOCOL_H

#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define VSPK_MAGIC            0x4B505356u  // "VSPK" in memory
#ifndef VSPK_PROTOCOL_VERSION  // tests build programs of another version
#define VSPK_PROTOCOL_VERSION 1u
#endif

#define VSPK_CHANNELS    8u
#define VSPK_RING_FRAMES 32768u  // a power of two
#define VSPK_MAX_RATES   16u
#define VSPK_MIN_RATE    8000u
#define VSPK_MAX_RATE    384000u

#define VSPK_CLOCK_MAX_PPM       500.0  // requests further from nominal are ignored
#define VSPK_CLOCK_STALE_SECONDS 3.0    // older requests mean that there is no router

// Attempts at a record before the reader gives up and keeps what it has.
#define VSPK_RECORD_TRIES 4

// Apple silicon has 128-byte cache lines, Intel fetches pairs of 64-byte lines.
#define VSPK_CACHE_LINE     128
#define VSPK_OWN_CACHE_LINE __attribute__((aligned(VSPK_CACHE_LINE)))

static_assert(__atomic_always_lock_free(4, 0) && __atomic_always_lock_free(8, 0),
              "shared memory needs lock-free atomics");
static_assert((VSPK_RING_FRAMES & (VSPK_RING_FRAMES - 1)) == 0, "ring indexes are masked");

// ------------------------------------------------------------------------------------------------
// Atomic access

static inline uint32_t vspk_load_u32(const uint32_t *p) {
    return __atomic_load_n(p, __ATOMIC_RELAXED);
}
static inline void vspk_store_u32(uint32_t *p, uint32_t v) {
    __atomic_store_n(p, v, __ATOMIC_RELAXED);
}
static inline uint64_t vspk_load_u64(const uint64_t *p) {
    return __atomic_load_n(p, __ATOMIC_RELAXED);
}
static inline void vspk_store_u64(uint64_t *p, uint64_t v) {
    __atomic_store_n(p, v, __ATOMIC_RELAXED);
}
static inline uint64_t vspk_load_acquire_u64(const uint64_t *p) {
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
}
static inline void vspk_store_release_u64(uint64_t *p, uint64_t v) {
    __atomic_store_n(p, v, __ATOMIC_RELEASE);
}

// Floating point values are stored as their bits.
static inline uint32_t vspk_f32_bits(float v) {
    uint32_t u;
    memcpy(&u, &v, sizeof u);
    return u;
}
static inline float vspk_bits_f32(uint32_t u) {
    float v;
    memcpy(&v, &u, sizeof v);
    return v;
}
static inline uint64_t vspk_f64_bits(double v) {
    uint64_t u;
    memcpy(&u, &v, sizeof u);
    return u;
}
static inline double vspk_bits_f64(uint64_t u) {
    double v;
    memcpy(&v, &u, sizeof v);
    return v;
}

// ------------------------------------------------------------------------------------------------
// Records: several values that belong together, under a sequence counter
//
// The counter is odd while the record is being written and 0 if it never was. The writer's
// copy of the counter is private. It starts at a value derived from the host time, so a new
// writer (after a restart) neither repeats the numbers of the previous one nor depends on what
// that one left behind, for example an odd counter after a crash.

typedef struct {
    uint64_t seq;  // the last even value published
} vspk_record_writer;

static inline void vspk_record_writer_init(vspk_record_writer *w, uint64_t host_time) {
    w->seq = (host_time | 1u) + 1u;
}

static inline void vspk_record_store(vspk_record_writer *w, uint64_t *seq, uint64_t *shared,
                                     const uint64_t *words, size_t count) {
    vspk_store_u64(seq, w->seq + 1);
    // Whoever sees one of the words below also sees the odd counter above (pairs with the
    // reader's acquire fence).
    __atomic_thread_fence(__ATOMIC_RELEASE);
    for (size_t i = 0; i < count; i++) vspk_store_u64(&shared[i], words[i]);
    w->seq += 2;
    vspk_store_release_u64(seq, w->seq);
}

typedef enum {
    VSPK_LOAD_OK = 0,
    VSPK_LOAD_NONE,  // there is no record, or not a valid one
    VSPK_LOAD_BUSY   // the writer was active in every attempt; the last known record still holds
} vspk_load_result;

// Unless the result is VSPK_LOAD_OK, `words` may hold a mixture.
static inline vspk_load_result vspk_record_load(const uint64_t *seq, const uint64_t *shared, uint64_t *words,
                                    size_t count) {
    for (int i = 0; i < VSPK_RECORD_TRIES; i++) {
        const uint64_t before = vspk_load_acquire_u64(seq);
        if (before == 0) return VSPK_LOAD_NONE;
        if (before & 1u) continue;
        for (size_t k = 0; k < count; k++) words[k] = vspk_load_u64(&shared[k]);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (vspk_load_u64(seq) == before) return VSPK_LOAD_OK;
    }
    return VSPK_LOAD_BUSY;
}

// ------------------------------------------------------------------------------------------------
// Time line

// Links the virtual device's sample time to the ring and to the host clock. A new `start` means
// that the reader must place the sound again. The anchor moves while a sound plays.
typedef struct {
    uint64_t start;                // start number, 0 = no time line; never repeats
    double sample_rate;            // Hz
    uint64_t start_position;       // ring position of the start's first frame
    int64_t start_sample;          // sample time of the start's first frame
    int64_t anchor_sample;         // sample time that is presented at anchor_host
    uint64_t anchor_host;          // host ticks
    double host_ticks_per_frame;
} vspk_timeline;

#define VSPK_TIMELINE_WORDS (sizeof(vspk_timeline) / sizeof(uint64_t))
static_assert(sizeof(vspk_timeline) == 7 * sizeof(uint64_t), "no padding");

// Whether a record can be calculated with. Rejects NaN and infinity too.
static inline bool vspk_timeline_valid(const vspk_timeline *t) {
    return t->start != 0 && t->sample_rate >= (double)VSPK_MIN_RATE &&
           t->sample_rate <= (double)VSPK_MAX_RATE && t->host_ticks_per_frame >= 1.0 &&
           t->host_ticks_per_frame < 1e9;
}

// Rounds to the nearest integer; NaN gives 0 and values out of range are clamped.
static inline int64_t vspk_round_i64(double v) {
    const double limit = 4611686018427387904.0;  // 2^62
    if (!(v == v)) return 0;
    if (v >= limit) return INT64_C(1) << 62;
    if (v <= -limit) return -(INT64_C(1) << 62);
    return (int64_t)(v < 0 ? v - 0.5 : v + 0.5);
}

// Integer arithmetic below wraps on nonsense input instead of being undefined.

// Ring position of a sample time.
static inline uint64_t vspk_timeline_position(const vspk_timeline *t, int64_t sample) {
    return t->start_position + ((uint64_t)sample - (uint64_t)t->start_sample);
}

// Sample time at a ring position.
static inline int64_t vspk_timeline_sample(const vspk_timeline *t, uint64_t position) {
    return (int64_t)((uint64_t)t->start_sample + (position - t->start_position));
}

// Host time at which a sample is presented by the virtual device.
static inline uint64_t vspk_timeline_host_time(const vspk_timeline *t, int64_t sample) {
    const int64_t frames = (int64_t)((uint64_t)sample - (uint64_t)t->anchor_sample);
    return t->anchor_host + (uint64_t)vspk_round_i64((double)frames * t->host_ticks_per_frame);
}

// Sample time presented at a host time, with its fraction, relative to the anchor's sample.
static inline double vspk_timeline_frames_since_anchor(const vspk_timeline *t, uint64_t host) {
    return (double)(int64_t)(host - t->anchor_host) / t->host_ticks_per_frame;
}

// ------------------------------------------------------------------------------------------------
// Configuration

typedef struct {
    uint32_t configured;             // 1 = an output is configured: the virtual device exists
    uint32_t rate_count;
    uint32_t rates[VSPK_MAX_RATES];  // nominal rates to offer, Hz
    uint32_t output_rate;            // the output's current nominal rate, Hz
    uint32_t latency_frames;         // latency to report, at output_rate
} vspk_config;

#define VSPK_CONFIG_WORDS (sizeof(vspk_config) / sizeof(uint64_t))
static_assert(sizeof(vspk_config) == 10 * sizeof(uint64_t), "no padding");

static inline bool vspk_rate_valid(uint32_t rate) {
    return rate >= VSPK_MIN_RATE && rate <= VSPK_MAX_RATE;
}

// Turns a copy of untrusted content into a configuration that is safe to use. Drops invalid and
// repeated rates; a latency above the ring size counts as 0. Returns false, leaving *out alone,
// if nothing usable remains; the caller then keeps its last good configuration.
static inline bool vspk_config_sanitize(const vspk_config *in, vspk_config *out) {
    vspk_config c;
    memset(&c, 0, sizeof c);
    if (in->configured > 1 || in->rate_count > VSPK_MAX_RATES) return false;
    if (in->configured) {
        bool offers_output_rate = false;
        c.configured = 1;
        for (uint32_t i = 0; i < in->rate_count; i++) {
            const uint32_t rate = in->rates[i];
            bool repeated = false;
            for (uint32_t k = 0; k < c.rate_count; k++) repeated = repeated || c.rates[k] == rate;
            if (!vspk_rate_valid(rate) || repeated) continue;
            c.rates[c.rate_count++] = rate;
            offers_output_rate = offers_output_rate || rate == in->output_rate;
        }
        if (!offers_output_rate) return false;
        c.output_rate = in->output_rate;
        c.latency_frames = in->latency_frames <= VSPK_RING_FRAMES ? in->latency_frames : 0;
    }
    *out = c;
    return true;
}

// ------------------------------------------------------------------------------------------------
// Layout

// Attached clients. The process ID and the generation of its attach share one value, so that
// they always match: vspk_client_pack. 0 = not attached.
typedef struct {
    uint32_t magic;             // VSPK_MAGIC, written last
    uint32_t protocol_version;
    uint64_t driver;
    uint64_t router;
    uint32_t monitor_count;
    uint32_t reserved;
    uint64_t saved_config_seq;  // the configuration restored from disk; see vspk_config_load
    uint64_t saved_config[VSPK_CONFIG_WORDS];
} VSPK_OWN_CACHE_LINE vspk_broker_block;

typedef struct {
    uint32_t io_running;     // 1 while any client runs IO on the virtual device
    uint32_t volume_gain;    // float bits: linear gain of the master volume
    uint32_t muted;
    uint32_t reserved;
    uint64_t rate_request;   // a client asked for this rate: vspk_rate_request_pack
    uint64_t io_cycles;      // statistics: write cycles,
    uint64_t gap_frames;     //   frames the client skipped,
    uint64_t dropped_frames; //   frames that came too late to be written
    uint64_t timeline_seq VSPK_OWN_CACHE_LINE;
    uint64_t timeline[VSPK_TIMELINE_WORDS];
} VSPK_OWN_CACHE_LINE vspk_driver_block;

// Ring positions count frames and never go back. See vspk_ring_write.
typedef struct {
    uint64_t write_begin;  // end of the range being written, published before the samples
    uint64_t write_end;    // end of what has been written, published after them
} VSPK_OWN_CACHE_LINE vspk_ring_positions;

typedef enum {
    VSPK_OUTPUT_STOPPED = 0,
    VSPK_OUTPUT_STARTING = 1,
    VSPK_OUTPUT_RUNNING = 2,
    VSPK_OUTPUT_MISSING = 3,
    VSPK_OUTPUT_IDLE = 4  // off until it is needed
} vspk_output_state;

typedef struct {
    uint64_t config_seq;
    uint64_t config[VSPK_CONFIG_WORDS];
    uint64_t clock_request VSPK_OWN_CACHE_LINE;  // double bits: host ticks per frame
    uint64_t clock_request_time;                 // host time of the last refresh
    uint32_t mode VSPK_OWN_CACHE_LINE;           // operating mode, as in the C API
    uint32_t output_state;                       // vspk_output_state
    uint32_t target_latency_frames;
    uint32_t measured_latency_frames;            // float bits
    uint64_t late_frames;                        // counters, SPEC 3.5
    uint64_t lost_frames;
    uint64_t skipped_frames;
    uint64_t clipped_samples;
    uint64_t output_restarts;
} VSPK_OWN_CACHE_LINE vspk_router_block;

typedef struct {
    vspk_broker_block broker;
    vspk_driver_block driver;
    vspk_ring_positions positions;  // written by the driver
    vspk_router_block router;
    // Written by the driver. Interleaved; the bits of a float are accessed as one 32-bit atomic.
    uint32_t ring[VSPK_RING_FRAMES * VSPK_CHANNELS] VSPK_OWN_CACHE_LINE;
} vspk_shared;

// Any change here needs a new VSPK_PROTOCOL_VERSION.
static_assert(offsetof(vspk_shared, broker) == 0, "layout");
static_assert(offsetof(vspk_shared, driver) == 128, "layout");
static_assert(offsetof(vspk_shared, positions) == 384, "layout");
static_assert(offsetof(vspk_shared, router) == 512, "layout");
static_assert(offsetof(vspk_shared, ring) == 896, "layout");
static_assert(sizeof(vspk_shared) == 896 + 1048576, "layout");
static_assert(offsetof(vspk_broker_block, driver) == 8, "layout");
static_assert(offsetof(vspk_broker_block, router) == 16, "layout");
static_assert(offsetof(vspk_broker_block, saved_config_seq) == 32, "layout");
static_assert(offsetof(vspk_driver_block, volume_gain) == 4, "layout");
static_assert(offsetof(vspk_driver_block, muted) == 8, "layout");
static_assert(offsetof(vspk_driver_block, rate_request) == 16, "layout");
static_assert(offsetof(vspk_driver_block, timeline_seq) == 128, "layout");
static_assert(offsetof(vspk_ring_positions, write_end) == 8, "layout");
static_assert(offsetof(vspk_router_block, clock_request) == 128, "layout");
static_assert(offsetof(vspk_router_block, clock_request_time) == 136, "layout");
static_assert(offsetof(vspk_router_block, mode) == 256, "layout");
static_assert(offsetof(vspk_router_block, output_restarts) == 304, "layout");

// Broker: publishes freshly allocated, zeroed memory.
static inline void vspk_shared_init(vspk_shared *s) {
    vspk_store_u32(&s->broker.protocol_version, VSPK_PROTOCOL_VERSION);
    __atomic_store_n(&s->broker.magic, VSPK_MAGIC, __ATOMIC_RELEASE);
}

static inline bool vspk_shared_valid(const vspk_shared *s) {
    return __atomic_load_n(&s->broker.magic, __ATOMIC_ACQUIRE) == VSPK_MAGIC &&
           vspk_load_u32(&s->broker.protocol_version) == VSPK_PROTOCOL_VERSION;
}

static inline uint64_t vspk_client_pack(int32_t pid, uint32_t generation) {
    return (uint64_t)generation << 32 | (uint32_t)pid;
}
static inline int32_t vspk_client_pid(uint64_t client) { return (int32_t)(uint32_t)client; }
static inline uint32_t vspk_client_generation(uint64_t client) { return (uint32_t)(client >> 32); }

// The counter tells a repeated request for the same rate from an old one. A new driver starts it
// at a value derived from the host time.
static inline uint64_t vspk_rate_request_pack(uint32_t rate, uint32_t counter) {
    return (uint64_t)counter << 32 | rate;
}
static inline uint32_t vspk_rate_request_rate(uint64_t request) { return (uint32_t)request; }
static inline uint32_t vspk_rate_request_counter(uint64_t request) {
    return (uint32_t)(request >> 32);
}

// ------------------------------------------------------------------------------------------------
// Access to the records and the clock request

static inline void vspk_timeline_store(vspk_shared *s, vspk_record_writer *w,
                                       const vspk_timeline *t) {
    uint64_t words[VSPK_TIMELINE_WORDS];
    memcpy(words, t, sizeof words);
    vspk_record_store(w, &s->driver.timeline_seq, s->driver.timeline, words, VSPK_TIMELINE_WORDS);
}

// The gain to apply, always within 0 to 1; anything else counts as silence.
static inline float vspk_volume_load(const vspk_shared *s) {
    const float gain = vspk_bits_f32(vspk_load_u32(&s->driver.volume_gain));
    return gain >= 0.0f && gain <= 1.0f ? gain : 0.0f;
}

// Changes *out only if the result is VSPK_LOAD_OK. On VSPK_LOAD_NONE the reader must drop the
// time line it has: the driver has been replaced.
static inline vspk_load_result vspk_timeline_load(const vspk_shared *s, vspk_timeline *out) {
    uint64_t words[VSPK_TIMELINE_WORDS];
    vspk_timeline t;
    const vspk_load_result result = vspk_record_load(&s->driver.timeline_seq, s->driver.timeline,
                                                     words, VSPK_TIMELINE_WORDS);
    if (result != VSPK_LOAD_OK) return result;
    memcpy(&t, words, sizeof t);
    if (!vspk_timeline_valid(&t)) return VSPK_LOAD_NONE;
    *out = t;
    return VSPK_LOAD_OK;
}

// Router: publishes the configuration.
static inline void vspk_config_store(vspk_shared *s, vspk_record_writer *w,
                                     const vspk_config *c) {
    uint64_t words[VSPK_CONFIG_WORDS];
    memcpy(words, c, sizeof words);
    vspk_record_store(w, &s->router.config_seq, s->router.config, words, VSPK_CONFIG_WORDS);
}

// Broker: publishes the configuration restored from disk.
static inline void vspk_saved_config_store(vspk_shared *s, vspk_record_writer *w,
                                           const vspk_config *c) {
    uint64_t words[VSPK_CONFIG_WORDS];
    memcpy(words, c, sizeof words);
    vspk_record_store(w, &s->broker.saved_config_seq, s->broker.saved_config, words,
                      VSPK_CONFIG_WORDS);
}

static inline bool vspk_config_load_from(const uint64_t *seq, const uint64_t *shared,
                                         vspk_config *out) {
    uint64_t words[VSPK_CONFIG_WORDS];
    vspk_config c;
    if (vspk_record_load(seq, shared, words, VSPK_CONFIG_WORDS) != VSPK_LOAD_OK) return false;
    memcpy(&c, words, sizeof c);
    return vspk_config_sanitize(&c, out);
}

// Reads the configuration in force: the router's, or the saved one as long as no router has
// published any in this memory. Returns false, leaving *out alone, if there is no usable one.
// The caller then keeps its last good configuration; if it has none yet, because it has just
// attached, it uses vspk_saved_config_load (the router may have died while writing).
static inline bool vspk_config_load(const vspk_shared *s, vspk_config *out) {
    const bool from_router = vspk_load_acquire_u64(&s->router.config_seq) != 0;
    return from_router
               ? vspk_config_load_from(&s->router.config_seq, s->router.config, out)
               : vspk_config_load_from(&s->broker.saved_config_seq, s->broker.saved_config, out);
}

static inline bool vspk_saved_config_load(const vspk_shared *s, vspk_config *out) {
    return vspk_config_load_from(&s->broker.saved_config_seq, s->broker.saved_config, out);
}

static inline void vspk_clock_request_store(vspk_shared *s, double host_ticks_per_frame,
                                            uint64_t now) {
    vspk_store_u64(&s->router.clock_request, vspk_f64_bits(host_ticks_per_frame));
    vspk_store_release_u64(&s->router.clock_request_time, now);
}

// Returns false, leaving *out alone, if there is no request, it is older than max_age (host
// ticks), or it is too far from the nominal host ticks per frame.
static inline bool vspk_clock_request_load(const vspk_shared *s, uint64_t now, uint64_t max_age,
                                           double nominal, double *out) {
    const uint64_t time = vspk_load_acquire_u64(&s->router.clock_request_time);
    const double request = vspk_bits_f64(vspk_load_u64(&s->router.clock_request));
    // The router may have refreshed it after the caller took `now`.
    const uint64_t age = now >= time ? now - time : time - now;
    if (time == 0 || age > max_age) return false;
    // Written so that NaN fails.
    if (!(fabs(request - nominal) <= nominal * (VSPK_CLOCK_MAX_PPM * 1e-6))) return false;
    *out = request;
    return true;
}

// ------------------------------------------------------------------------------------------------
// Ring
//
// The frame at position p is stored at index p mod VSPK_RING_FRAMES. The writer never looks at
// the readers, so it may overwrite what is being read. It therefore announces the end of the
// range it is about to write (write_begin) before touching the samples, and publishes write_end
// after them. A reader takes frames below write_end, copies them, and then drops those that
// write_begin says may have been overwritten in the meantime. In order:
//
//   writer                                  reader
//   write_begin = end      (relaxed)        load write_end     (acquire)
//   release fence                           load samples       (relaxed)
//   store samples          (relaxed)        acquire fence
//   write_end = end        (release)        load write_begin   (relaxed)
//
// - Reading write_end synchronizes with its store, so every frame below it has been written.
// - If the reader saw a sample from a newer lap, the fences synchronize, so it also sees that
//   lap's write_begin and drops the frame.

typedef struct {
    uint64_t end;  // private copy of write_end
} vspk_ring_writer;

static inline void vspk_ring_store_frames(vspk_shared *s, uint64_t position, const float *src,
                                          uint64_t frames) {
    for (uint64_t f = 0; f < frames; f++) {
        uint32_t *slot = &s->ring[((position + f) & (VSPK_RING_FRAMES - 1)) * VSPK_CHANNELS];
        for (uint32_t c = 0; c < VSPK_CHANNELS; c++)
            vspk_store_u32(&slot[c], src ? vspk_f32_bits(src[f * VSPK_CHANNELS + c]) : 0);
    }
}

typedef struct {
    uint64_t gap;      // frames filled with silence before the block
    uint32_t dropped;  // frames not written because their positions had been written before
} vspk_ring_write_result;

// Writes a block at its position; a null src is silence. Frames between the end of the last block and this one become
// silence; a gap of a whole ring or more clears the ring. Positions never go back: frames at
// positions already written are dropped, since a reader could not notice that they changed.
static inline vspk_ring_write_result vspk_ring_write(vspk_shared *s, vspk_ring_writer *w,
                                                     uint64_t position, const float *src,
                                                     uint32_t frames) {
    vspk_ring_write_result result = {0, 0};
    if (position < w->end) {
        const uint64_t written = w->end - position;
        result.dropped = written < frames ? (uint32_t)written : frames;
        if (written >= frames) return result;
        position = w->end;
        if (src) src += (size_t)result.dropped * VSPK_CHANNELS;
        frames -= result.dropped;
    }
    const uint64_t end = position + frames;
    result.gap = position - w->end;
    const uint64_t fill = result.gap < VSPK_RING_FRAMES ? result.gap : VSPK_RING_FRAMES;

    vspk_store_u64(&s->positions.write_begin, end);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    vspk_ring_store_frames(s, position - fill, NULL, fill);
    vspk_ring_store_frames(s, position, src, frames);
    vspk_store_release_u64(&s->positions.write_end, end);
    w->end = end;
    return result;
}

// Attaches a new writer and clears the ring. `position` must not lie below anything a previous
// writer of the same memory used, and that writer must be gone. The host time in ticks fulfils
// the first: it runs faster than any sample rate. Writing continues one ring further, at w->end,
// so that a reader in the middle of a copy finds all of its old frames lost.
//
// Do not reset the two positions in any other way: write_begin may be the only trace of a write
// that a crash interrupted.
static inline void vspk_ring_writer_init(vspk_shared *s, vspk_ring_writer *w, uint64_t position) {
    w->end = position;
    vspk_ring_write(s, w, position + VSPK_RING_FRAMES, NULL, 0);
}

typedef struct {
    uint32_t lost;  // frames already overwritten, at the beginning of the block
    uint32_t late;  // frames not written yet, at the end of the block
} vspk_ring_read_result;

// Copies the frames at `position` to dst. Lost and late frames become silence. Changes nothing
// in the shared memory, so any number of readers can use the ring.
static inline vspk_ring_read_result vspk_ring_read(const vspk_shared *s, uint64_t position,
                                                   float *dst, uint32_t frames) {
    vspk_ring_read_result result = {0, 0};
    const uint64_t end = vspk_load_acquire_u64(&s->positions.write_end);
    const uint64_t available = end > position ? end - position : 0;
    const uint32_t readable = available < frames ? (uint32_t)available : frames;

    for (uint32_t f = 0; f < readable; f++) {
        const uint32_t *slot =
            &s->ring[((position + f) & (VSPK_RING_FRAMES - 1)) * VSPK_CHANNELS];
        for (uint32_t c = 0; c < VSPK_CHANNELS; c++)
            dst[(size_t)f * VSPK_CHANNELS + c] = vspk_bits_f32(vspk_load_u32(&slot[c]));
    }
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    const uint64_t begin = vspk_load_u64(&s->positions.write_begin);
    const uint64_t oldest = begin > VSPK_RING_FRAMES ? begin - VSPK_RING_FRAMES : 0;

    if (oldest > position)
        result.lost = oldest - position < readable ? (uint32_t)(oldest - position) : readable;
    result.late = frames - readable;
    memset(dst, 0, (size_t)result.lost * VSPK_CHANNELS * sizeof *dst);
    memset(dst + (size_t)readable * VSPK_CHANNELS, 0,
           (size_t)result.late * VSPK_CHANNELS * sizeof *dst);
    return result;
}

#endif  // VSPK_PROTOCOL_H
