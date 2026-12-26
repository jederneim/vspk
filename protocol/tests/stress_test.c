// SPDX-License-Identifier: BSL-1.0
//
// Two threads on one ring and one record: the writer runs flat out and laps the reader, which
// checks every frame it was given against what belongs at that position.

#include <pthread.h>
#include <time.h>

#include "check.h"

enum { BLOCK = 512, READ_FRAMES = 1024 };

// The test ends when the reader has been overtaken this often in the middle of a copy.
#define WANTED_RACES 2000
#define MIN_SECONDS  1.0
#define MAX_SECONDS  30.0

static vspk_shared *shared;
static uint32_t stop;

static uint64_t mix(uint64_t v) {
    v *= UINT64_C(0x9E3779B97F4A7C15);
    return v ^ (v >> 32);
}

// Some blocks are never written, one long stretch in every 1024 blocks is longer than the ring.
static bool is_gap(uint64_t position) {
    const uint64_t block = position / BLOCK;
    return (block & 1023) < 70 || mix(block) % 8 == 0;
}

// Distinct for 32 laps, and never 0 outside gaps.
static float expected(uint64_t position, uint32_t channel) {
    if (is_gap(position)) return 0.0f;
    return (float)((position * VSPK_CHANNELS + channel) & 0x7FFFFF) + 1.0f;
}

static void *writer_main(void *context) {
    (void)context;
    vspk_ring_writer ring;
    vspk_record_writer record;
    vspk_ring_writer_init(shared, &ring, 0);
    vspk_record_writer_init(&record, 1);
    float block[BLOCK * VSPK_CHANNELS];
    for (uint64_t p = VSPK_RING_FRAMES; !__atomic_load_n(&stop, __ATOMIC_RELAXED); p += BLOCK) {
        if (is_gap(p)) continue;
        for (uint32_t f = 0; f < BLOCK; f++)
            for (uint32_t c = 0; c < VSPK_CHANNELS; c++)
                block[f * VSPK_CHANNELS + c] = expected(p + f, c);
        const vspk_ring_write_result r = vspk_ring_write(shared, &ring, p, block, BLOCK);
        CHECK(r.dropped == 0);

        vspk_timeline t;
        t.start = p;
        t.sample_rate = 48000.0;
        t.start_position = p + 1;
        t.start_sample = (int64_t)p + 2;
        t.anchor_sample = (int64_t)p + 3;
        t.anchor_host = p + 4;
        t.host_ticks_per_frame = 1.0 + (double)(p % 1000000);
        vspk_timeline_store(shared, &record, &t);
    }
    return NULL;
}

static double seconds(void) {
    return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) * 1e-9;
}

int main(void) {
    shared = new_shared();
    pthread_t writer;
    CHECK(pthread_create(&writer, NULL, writer_main, NULL) == 0);

    uint64_t races = 0, good = 0, lost = 0, late = 0, records = 0, last_record = 0;
    static float out[READ_FRAMES * VSPK_CHANNELS];
    const double begin_time = seconds();
    double elapsed = 0.0;
    for (uint64_t i = 0; elapsed < MIN_SECONDS || (races < WANTED_RACES && elapsed < MAX_SECONDS);
         i++) {
        // Aim around the oldest frame, where the writer is about to overwrite, and sometimes
        // around the newest or at any place between them.
        const uint64_t begin = vspk_load_u64(&shared->positions.write_begin);
        if (begin < 3 * VSPK_RING_FRAMES) continue;
        uint64_t position = begin - VSPK_RING_FRAMES - READ_FRAMES / 2 + mix(i) % 4096;
        if (i % 8 == 1) position = begin - mix(i) % (2 * READ_FRAMES);
        if (i % 8 == 2) position = begin - mix(i) % VSPK_RING_FRAMES;
        const uint64_t before = vspk_load_acquire_u64(&shared->positions.write_begin);
        const vspk_ring_read_result r = vspk_ring_read(shared, position, out, READ_FRAMES);
        CHECK(r.lost + r.late <= READ_FRAMES);
        for (uint32_t f = 0; f < READ_FRAMES; f++) {
            const bool silent = f < r.lost || f >= READ_FRAMES - r.late;
            for (uint32_t c = 0; c < VSPK_CHANNELS; c++) {
                const float want = silent ? 0.0f : expected(position + f, c);
                const float got = out[f * VSPK_CHANNELS + c];
                if (got != want) {
                    fprintf(stderr, "position %llu + %u, channel %u: %f instead of %f\n",
                            (unsigned long long)position, f, c, (double)got, (double)want);
                    return 1;
                }
            }
        }
        const uint64_t oldest = before - VSPK_RING_FRAMES;
        const uint64_t lost_before = oldest > position ? oldest - position : 0;
        if (r.lost > lost_before) races++;
        lost += r.lost;
        late += r.late;
        good += READ_FRAMES - r.lost - r.late;

        vspk_timeline t;
        if (vspk_timeline_load(shared, &t) == VSPK_LOAD_OK) {
            CHECK(t.start_position == t.start + 1 && t.start_sample == (int64_t)t.start + 2);
            CHECK(t.anchor_sample == (int64_t)t.start + 3 && t.anchor_host == t.start + 4);
            CHECK(t.host_ticks_per_frame == 1.0 + (double)(t.start % 1000000));
            CHECK(t.start >= last_record);
            last_record = t.start;
            records++;
        }
        elapsed = seconds() - begin_time;
    }
    __atomic_store_n(&stop, 1, __ATOMIC_RELAXED);
    pthread_join(writer, NULL);
    printf("%.1f s: %llu races, frames %llu good, %llu lost, %llu late; %llu records\n", elapsed,
           (unsigned long long)races, (unsigned long long)good, (unsigned long long)lost,
           (unsigned long long)late, (unsigned long long)records);
    CHECK(races > 0 && good > 0 && lost > 0 && late > 0 && records > 0);
    return 0;
}
