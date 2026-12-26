// SPDX-License-Identifier: BSL-1.0
//
// Hunts for missing memory ordering in the ring and in the records. Blocks of a single frame
// keep the samples and the positions only a few instructions apart, so a reordering has a chance
// to show; the larger blocks of stress_test hide it. FINDINGS.md F-44 lists which removed fences
// this finds on Apple silicon. The others rest on the reasoning in protocol.h. On Intel only the
// compiler can reorder.

#include <pthread.h>
#include <time.h>

#include "check.h"

#define TEST_NANOSECONDS UINT64_C(4000000000)  // each for ring and record

static vspk_shared *shared;
static uint32_t stop;

// Distinct for 32 laps.
static float expected(uint64_t position, uint32_t channel) {
    return (float)((position * VSPK_CHANNELS + channel) & 0x7FFFFF) + 1.0f;
}

static void *writer_main(void *context) {
    (void)context;
    vspk_ring_writer w;
    vspk_ring_writer_init(shared, &w, 0);
    float frame[VSPK_CHANNELS];
    for (uint64_t p = w.end; !__atomic_load_n(&stop, __ATOMIC_RELAXED); p++) {
        for (uint32_t c = 0; c < VSPK_CHANNELS; c++) frame[c] = expected(p, c);
        vspk_ring_write(shared, &w, p, frame, 1);
    }
    return NULL;
}

enum { WORDS = 7 };

static void *record_writer_main(void *context) {
    (void)context;
    vspk_record_writer w;
    vspk_record_writer_init(&w, 1);
    uint64_t words[WORDS];
    for (uint64_t n = 1; !__atomic_load_n(&stop, __ATOMIC_RELAXED); n++) {
        for (size_t i = 0; i < WORDS; i++) words[i] = n;
        vspk_record_store(&w, &shared->driver.timeline_seq, shared->driver.timeline, words, WORDS);
        // Leave the reader a chance to find the record at rest.
        for (volatile uint64_t pause = n % 32; pause > 0; pause = pause - 1) {
        }
    }
    return NULL;
}

static void test_record(void) {
    pthread_t writer;
    __atomic_store_n(&stop, 0, __ATOMIC_RELAXED);
    CHECK(pthread_create(&writer, NULL, record_writer_main, NULL) == 0);
    uint64_t good = 0, bad = 0;
    const uint64_t begin_time = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    while (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - begin_time < TEST_NANOSECONDS) {
        for (int k = 0; k < 1000; k++) {
            uint64_t words[WORDS];
            if (vspk_record_load(&shared->driver.timeline_seq, shared->driver.timeline, words,
                                 WORDS) != VSPK_LOAD_OK)
                continue;
            bool same = true;
            for (size_t i = 1; i < WORDS; i++) same = same && words[i] == words[0];
            good += same;
            bad += !same;
        }
    }
    __atomic_store_n(&stop, 1, __ATOMIC_RELAXED);
    pthread_join(writer, NULL);
    printf("records: %llu good, %llu torn\n", (unsigned long long)good, (unsigned long long)bad);
    CHECK(good > 0 && bad == 0);
}

int main(void) {
    shared = new_shared();
    pthread_t writer;
    CHECK(pthread_create(&writer, NULL, writer_main, NULL) == 0);

    uint64_t good = 0, lost = 0, bad = 0, n = 0;
    const uint64_t begin_time = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    while (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - begin_time < TEST_NANOSECONDS) {
        for (int k = 0; k < 1000; k++, n++) {
            const uint64_t begin = vspk_load_u64(&shared->positions.write_begin);
            if (begin < 3 * VSPK_RING_FRAMES) continue;
            // In turn the oldest frames, about to be overwritten, and the newest.
            const uint64_t position = (n & 1) ? begin - VSPK_RING_FRAMES + (n >> 1) % 64
                                              : begin - 1 - (n >> 1) % 4;
            const uint32_t frames = 1 + (uint32_t)(n >> 8) % 2;
            float out[2 * VSPK_CHANNELS];
            const vspk_ring_read_result r = vspk_ring_read(shared, position, out, frames);
            lost += r.lost;
            for (uint32_t f = r.lost; f < frames - r.late; f++) {
                bool same = true;
                for (uint32_t c = 0; c < VSPK_CHANNELS; c++)
                    same = same && out[f * VSPK_CHANNELS + c] == expected(position + f, c);
                good += same;
                bad += !same;
            }
        }
    }
    __atomic_store_n(&stop, 1, __ATOMIC_RELAXED);
    pthread_join(writer, NULL);
    printf("frames: %llu good, %llu lost, %llu wrong\n", (unsigned long long)good,
           (unsigned long long)lost, (unsigned long long)bad);
    CHECK(good > 0 && lost > 0 && bad == 0);
    test_record();
    return 0;
}
