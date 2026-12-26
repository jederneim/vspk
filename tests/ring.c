// SPDX-License-Identifier: BSL-1.0
//
// The test client's actions on what the driver writes and reads: a stand-in for the router.

#include <mach/mach_time.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "testclient.h"

static double ticks_per_second(void) {
    mach_timebase_info_data_t timebase;
    mach_timebase_info(&timebase);
    return 1e9 * timebase.denom / timebase.numer;
}
static double seconds_since(uint64_t start) {
    return (double)(mach_absolute_time() - start) / ticks_per_second();
}

void vspk_show_driver(const vspk_shared *s) {
    const vspk_driver_block *d = &s->driver;
    const uint64_t request = vspk_load_u64(&d->rate_request);
    vspk_timeline t;
    printf("io_running=%u\n", vspk_load_u32(&d->io_running));
    printf("gain=%.6f\nmuted=%u\n", (double)vspk_bits_f32(vspk_load_u32(&d->volume_gain)),
           vspk_load_u32(&d->muted));
    printf("rate_request=%u #%u\n", vspk_rate_request_rate(request),
           vspk_rate_request_counter(request));
    printf("cycles=%llu gap=%llu dropped=%llu\n", vspk_load_u64(&d->io_cycles),
           vspk_load_u64(&d->gap_frames), vspk_load_u64(&d->dropped_frames));
    if (vspk_timeline_load(s, &t) != VSPK_LOAD_OK) {
        puts("timeline=none");
        return;
    }
    printf("timeline=start %llu, %.0f Hz, anchor %lld, %+.2f ppm\n", t.start, t.sample_rate,
           t.anchor_sample,
           (t.host_ticks_per_frame * t.sample_rate / ticks_per_second() - 1) * 1e6);
}

bool vspk_wait_start(const vspk_shared *s, uint64_t *last_start, double limit) {
    const uint64_t begin = mach_absolute_time();
    vspk_timeline t;
    do {
        if (vspk_timeline_load(s, &t) == VSPK_LOAD_OK && t.start != *last_start &&
            vspk_load_u32(&s->driver.io_running)) {
            *last_start = t.start;
            printf("started: %.0f Hz\n", t.sample_rate);
            return true;
        }
        usleep(1000);
    } while (seconds_since(begin) < limit);
    puts("no new start");
    return false;
}

// ---- Recording

static void put_u32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> 8 * i);
}
static bool write_wav_header(FILE *file, uint32_t rate, uint32_t frames) {
    const uint32_t frame = VSPK_CHANNELS * 4, bytes = frames * frame;
    uint8_t h[44] = "RIFF....WAVEfmt ";
    put_u32(h + 4, 36 + bytes);
    put_u32(h + 16, 16);
    put_u32(h + 20, 3 | VSPK_CHANNELS << 16);  // IEEE float
    put_u32(h + 24, rate);
    put_u32(h + 28, rate * frame);
    put_u32(h + 32, frame | 32u << 16);
    memcpy(h + 36, "data", 4);
    put_u32(h + 40, bytes);
    return fwrite(h, sizeof h, 1, file) == 1;
}

// Follows the write position, about 50 ms behind.
bool vspk_record(const vspk_shared *s, double seconds, const char *path) {
    enum { BLOCK = 1024 };
    static float block[BLOCK * VSPK_CHANNELS];
    vspk_timeline t;
    if (vspk_timeline_load(s, &t) != VSPK_LOAD_OK) {
        puts("nothing to record");
        return false;
    }
    const uint32_t rate = (uint32_t)t.sample_rate, wanted = (uint32_t)(seconds * t.sample_rate);
    uint32_t frames = 0;
    uint64_t lost = 0, position = vspk_load_acquire_u64(&s->positions.write_end);
    const uint64_t begin = mach_absolute_time();
    FILE *file = fopen(path, "wb");
    bool ok = file && write_wav_header(file, rate, wanted);
    while (ok && frames < wanted && seconds_since(begin) < seconds + 2) {
        const uint32_t count = wanted - frames < BLOCK ? wanted - frames : BLOCK;
        if (vspk_load_acquire_u64(&s->positions.write_end) < position + count) {
            usleep(5000);
            continue;
        }
        lost += vspk_ring_read(s, position, block, count).lost;
        ok = fwrite(block, VSPK_CHANNELS * sizeof(float), count, file) == count;
        frames += count;
        position += count;
    }
    // If the sound ended early, the header has to say so.
    if (ok && frames < wanted) ok = fseek(file, 0, SEEK_SET) == 0 &&
                                    write_wav_header(file, rate, frames);
    if (file) ok = fclose(file) == 0 && ok;
    printf("recorded %u of %u frames at %u Hz, %llu lost\n", frames, wanted, rate, lost);
    return ok && frames == wanted && lost == 0;
}

// ---- What a router does

// Asks for a clock that is off by `ppm` for a while, and measures the virtual device's.
bool vspk_drive_clock(vspk_shared *s, double ppm, double seconds) {
    const uint64_t begin = mach_absolute_time();
    vspk_timeline first, last;
    if (vspk_timeline_load(s, &first) != VSPK_LOAD_OK) {
        puts("IO does not run");
        return false;
    }
    while (seconds_since(begin) < seconds) {
        vspk_clock_request_store(
            s, ticks_per_second() / first.sample_rate * (1 + ppm * 1e-6), mach_absolute_time());
        usleep(200000);
    }
    if (vspk_timeline_load(s, &last) != VSPK_LOAD_OK || last.start != first.start) {
        puts("IO has restarted");
        return false;
    }
    printf("clock: %+.2f ppm at first, %+.2f ppm now\n",
           (first.host_ticks_per_frame * first.sample_rate / ticks_per_second() - 1) * 1e6,
           (last.host_ticks_per_frame * last.sample_rate / ticks_per_second() - 1) * 1e6);
    return true;
}

// Asks once. The request is valid for 3 s, so it can be there before IO starts.
void vspk_request_clock(vspk_shared *s, double rate, double ppm) {
    vspk_clock_request_store(s, ticks_per_second() / rate * (1 + ppm * 1e-6),
                             mach_absolute_time());
}

// Fills everything a driver looks at with garbage, again and again. Small fields change much more
// often than the ring. Leaves the garbage there: only a new broker has clean memory.
void vspk_write_garbage(const vspk_attachment *a, double seconds) {
    uint32_t *words = (uint32_t *)a->shared;
    const uint64_t begin = mach_absolute_time();
    uint64_t rounds = 0;
    for (; seconds_since(begin) < seconds; rounds++) {
        const size_t count = (rounds % 64 ? offsetof(vspk_shared, ring) : sizeof *a->shared) / 4;
        for (size_t i = 0; i < count; i++) {
            const uint32_t random = arc4random();
            // Often values that numbers and counters stumble over.
            static const uint32_t nasty[] = {0, 1, 0xffffffffu, 0x7fffffffu, 0x80000000u,
                                             0x7ff00000u, 0x7ff80000u, 0xfff00000u};
            vspk_store_u32(&words[i], random & 8 ? nasty[random & 7] : arc4random());
        }
        // Sometimes a configuration and a clock request that are valid but absurd.
        if (rounds % 5 == 0) {
            vspk_record_writer writer;
            vspk_config config = {.configured = 1, .rate_count = 2, .latency_frames = arc4random()};
            config.rates[0] = VSPK_MIN_RATE + arc4random_uniform(VSPK_MAX_RATE - VSPK_MIN_RATE);
            config.rates[1] = config.output_rate = arc4random() & 1 ? 44100 : 48000;
            vspk_record_writer_init(&writer, mach_absolute_time());
            vspk_config_store(a->shared, &writer, &config);
            vspk_clock_request_store(a->shared, ticks_per_second() / config.output_rate * 1.0004,
                                     mach_absolute_time());
        }
        vspk_client_notify(a);
        usleep(rounds % 16 ? 500 : 50000);
    }
    printf("%llu rounds of garbage\n", rounds);
}
