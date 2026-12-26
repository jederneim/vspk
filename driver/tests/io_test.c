// SPDX-License-Identifier: BSL-1.0
//
// Tests of the driver's realtime part with a simulated host clock: clock, time line, ring writer,
// statistics and the replacement of the shared memory. At the end the same with threads, for
// ThreadSanitizer.

#include <math.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>

#include "check.h"
#include "io.h"

#define BLOCK  512
#define PERIOD 16384

static_assert(VSPK_ZERO_TIME_STAMP_PERIOD == PERIOD, "SPEC 4");

static uint64_t random_state = 88172645463325252u;

static uint64_t next_random(void) {
    random_state ^= random_state << 13;
    random_state ^= random_state >> 7;
    random_state ^= random_state << 17;
    return random_state;
}

static void fill_random(void *memory, size_t size) {
    uint8_t *bytes = memory;
    for (size_t i = 0; i < size; i += 8) {
        const uint64_t r = next_random();
        memcpy(bytes + i, &r, size - i < 8 ? size - i : 8);
    }
}

// Everything the driver writes.
static void fill_driver_fields(vspk_shared *s) {
    fill_random(&s->driver, sizeof s->driver);
    fill_random(&s->positions, sizeof s->positions);
    fill_random(s->ring, sizeof s->ring);
}

static vspk_link *link_of(vspk_shared *s, uint64_t now) {
    static uint64_t number;
    vspk_link *link = calloc(1, sizeof *link);
    CHECK(link);
    link->attachment.shared = s;
    link->attachment.size = sizeof *s;
    link->shared = s;
    link->number = ++number;
    vspk_link_init(link, now);
    return link;
}

static vspk_link *new_link(uint64_t now) {
    vspk_shared *s = new_shared();
    fill_driver_fields(s);
    return link_of(s, now);
}

static void free_link(vspk_link *link) {
    if (!link) return;
    free(link->shared);
    free(link);
}

static double ppm(double value, double nominal) { return (value / nominal - 1.0) * 1e6; }

static double with_ppm(double nominal, double offset) { return nominal * (1.0 + offset * 1e-6); }

static uint64_t distance(uint64_t a, uint64_t b) { return a > b ? a - b : b - a; }

// ------------------------------------------------------------------------------------------------
// Clock

static const double host_clocks[] = {24e6, 1e9};

static void test_clock_periods(void) {
    const double rates[] = {8000.0, 44100.0, 48000.0, 192000.0, 384000.0};
    for (size_t h = 0; h < 2; h++)
        for (size_t r = 0; r < 5; r++) {
            const double nominal = host_clocks[h] / rates[r];
            const double period = PERIOD * nominal;
            const uint64_t t0 = UINT64_C(1) << 58;  // a double cannot hold single ticks here
            vspk_clock c;
            memset(&c, 0, sizeof c);
            c.ticks_per_second = host_clocks[h];
            vspk_clock_start(&c, rates[r], t0, 0.0);
            CHECK(c.sample == 0 && c.host == t0);
            CHECK(c.rate == rates[r]);
            CHECK(fabs(ppm(c.nominal, nominal)) < 1e-6);
            CHECK(fabs(ppm(c.ticks_per_frame, nominal)) < 1e-6);

            // Calls at irregular times, many in each period.
            uint64_t elapsed = 0;
            uint64_t periods = 0;
            while (periods < 50) {
                elapsed += next_random() % (uint64_t)(period / 5);
                const vspk_clock before = c;
                const bool advanced = vspk_clock_advance(&c, t0 + elapsed, 0.0);
                CHECK(c.sample % PERIOD == 0);
                CHECK(advanced == (c.sample != before.sample));
                if (advanced) {
                    CHECK(c.sample == before.sample + PERIOD);
                    periods++;
                } else {
                    CHECK(c.host == before.host);
                    CHECK(c.ticks_per_frame == before.ticks_per_frame);
                }
                // It is the last period that has begun.
                const double exact = (double)periods * period;
                CHECK(fabs((double)(c.host - t0) - exact) <= 1.001);
                CHECK(exact <= (double)elapsed + 1.001);
                CHECK(exact + period >= (double)elapsed - 1.001);
            }

            // Another thread may come with a slightly older time.
            const vspk_clock before = c;
            CHECK(!vspk_clock_advance(&c, c.host - 1, 0.0));
            CHECK(!vspk_clock_advance(&c, c.host - 100000, 0.0));
            CHECK(c.host == before.host && c.sample == before.sample);
        }
}

static void test_clock_rounding(void) {
    const double hours = 12.0;
    const double offsets[] = {0.0, 38.123};
    for (size_t h = 0; h < 2; h++)
        for (size_t o = 0; o < 2; o++) {
            const double nominal = host_clocks[h] / 44100.0;
            const double request = o == 0 ? 0.0 : with_ppm(nominal, offsets[o]);
            const double used = o == 0 ? nominal : request;
            const uint64_t t0 = UINT64_C(1) << 58;
            vspk_clock c;
            memset(&c, 0, sizeof c);
            c.ticks_per_second = host_clocks[h];
            vspk_clock_start(&c, 44100.0, t0, request);
            CHECK(c.ticks_per_frame == used);
            const uint64_t periods = (uint64_t)(hours * 3600.0 * 44100.0 / PERIOD);
            for (uint64_t k = 1; k <= periods; k++) {
                const double exact = (double)k * PERIOD * used;
                CHECK(vspk_clock_advance(&c, t0 + (uint64_t)exact + 2 + next_random() % 1000,
                                         request));
                CHECK(c.sample == (int64_t)(k * PERIOD));
                CHECK(fabs((double)(c.host - t0) - exact) <= 1.001);
                CHECK(c.host_fraction >= 0.0 && c.host_fraction <= 1.0);
            }
        }
}

static void test_clock_steps(void) {
    const double nominal = 24e6 / 48000.0;
    vspk_clock c;
    memset(&c, 0, sizeof c);
    c.ticks_per_second = 24e6;
    const uint64_t t0 = 123456789;
    vspk_clock_start(&c, 48000.0, t0, 0.0);

    // Up to 101 ppm, down to -7 ppm, back to nominal without a request. The last step is shorter.
    const double requests[] = {101.0, -7.0, 0.0};
    double current = 0.0;
    for (size_t r = 0; r < 3; r++) {
        const double request = requests[r] == 0.0 ? 0.0 : with_ppm(nominal, requests[r]);
        for (int i = 0; i < 70; i++) {
            const vspk_clock before = c;
            const double next = (double)before.host + PERIOD * before.ticks_per_frame;
            CHECK(vspk_clock_advance(&c, (uint64_t)next + 2, request));
            // The period that has passed had the old rate; the new one applies from here on.
            CHECK(fabs((double)c.host - next) <= 1.001);
            current += fmax(-2.0, fmin(2.0, requests[r] - current));
            CHECK(fabs(ppm(c.ticks_per_frame, nominal) - current) < 0.001);
            // Not a new period: no step.
            CHECK(!vspk_clock_advance(&c, c.host + 1000, with_ppm(nominal, 400.0)));
            CHECK(fabs(ppm(c.ticks_per_frame, nominal) - current) < 0.001);
        }
        CHECK(fabs(current - requests[r]) < 1e-9);
    }
}

static void test_clock_late_call(void) {
    const double nominal = 24e6 / 48000.0;
    vspk_clock c;
    memset(&c, 0, sizeof c);
    c.ticks_per_second = 24e6;
    vspk_clock_start(&c, 48000.0, 1000, 0.0);
    CHECK(vspk_clock_advance(&c, 1000 + (uint64_t)(10.5 * PERIOD * nominal),
                             with_ppm(nominal, 300.0)));
    CHECK(c.sample == 10 * PERIOD);
    CHECK(distance(c.host, 1000 + (uint64_t)(10 * PERIOD * nominal)) <= 1);
    const double step = ppm(c.ticks_per_frame, nominal);
    CHECK(step > 0.0 && step <= 2.0 * 10 + 0.001);
}

// ------------------------------------------------------------------------------------------------
// Clock requests in the shared memory

static vspk_timeline load_timeline(const vspk_shared *s) {
    vspk_timeline t;
    CHECK(vspk_timeline_load(s, &t) == VSPK_LOAD_OK);
    return t;
}

static void check_anchor(const vspk_shared *s, vspk_clock_pair pair) {
    const vspk_timeline t = load_timeline(s);
    CHECK(t.anchor_sample == pair.sample);
    CHECK(t.anchor_host == pair.host);
    CHECK(t.host_ticks_per_frame == pair.ticks_per_frame);
}

// Goes to the next period and compares it with the one before.
static vspk_clock_pair next_period(vspk_io *io, uint64_t *now) {
    const vspk_clock_pair last = vspk_io_zero_time_stamp(io, *now);
    const double length = PERIOD * last.ticks_per_frame;
    *now = last.host + (uint64_t)length + 3;
    const vspk_clock_pair pair = vspk_io_zero_time_stamp(io, *now);
    CHECK(pair.sample == last.sample + PERIOD);
    CHECK(fabs((double)(pair.host - last.host) - length) <= 1.001);
    return pair;
}

static void test_requests(void) {
    const double tps = 24e6;
    const double nominal = tps / 48000.0;
    uint64_t now = 5000000000;
    vspk_io io;
    vspk_io_init(&io, tps);
    vspk_link *link = new_link(now);
    vspk_shared *s = link->shared;
    CHECK(vspk_io_replace_link(&io, link, false, now) == NULL);

    // A valid request is taken at once at the start.
    vspk_clock_request_store(s, with_ppm(nominal, 100.0), now);
    now += 1000;
    vspk_io_start(&io, 48000.0, now);
    const uint64_t start = now;
    vspk_clock_pair pair = vspk_io_zero_time_stamp(&io, now);
    CHECK(pair.sample == 0 && pair.host == start);
    CHECK(pair.ticks_per_frame == with_ppm(nominal, 100.0));
    check_anchor(s, pair);

    // Then small steps, as long as the router refreshes it.
    double expected = 100.0;
    for (int i = 0; i < 40; i++) {
        vspk_clock_request_store(s, with_ppm(nominal, 50.0), now);
        pair = next_period(&io, &now);
        expected = fmax(50.0, expected - 2.0);
        CHECK(fabs(ppm(pair.ticks_per_frame, nominal) - expected) < 0.001);
        check_anchor(s, pair);
    }
    CHECK(expected == 50.0);

    // The router is gone: the last request holds for 3 s, then the clock returns to nominal.
    const uint64_t refreshed = now;
    vspk_clock_request_store(s, with_ppm(nominal, 50.0), refreshed);
    int held = 0;
    for (int i = 0; i < 50; i++) {
        pair = next_period(&io, &now);
        if ((double)(now - refreshed) > 3.0 * tps) expected = fmax(0.0, expected - 2.0);
        else held++;
        CHECK(fabs(ppm(pair.ticks_per_frame, nominal) - expected) < 0.001);
    }
    CHECK(held == 8 && expected == 0.0);

    // Requests just within the limits count, others do not.
    const double limits[] = {499.99, -499.99};
    for (size_t i = 0; i < 2; i++) {
        vspk_io_stop(&io);
        vspk_clock_request_store(s, with_ppm(nominal, limits[i]), now);
        vspk_io_start(&io, 48000.0, now);
        pair = vspk_io_zero_time_stamp(&io, now);
        CHECK(fabs(ppm(pair.ticks_per_frame, nominal) - limits[i]) < 0.001);
    }
    const double bad[] = {with_ppm(nominal, 501.0), with_ppm(nominal, -501.0),
                          tps / 44100.0, 0.0, -nominal, 1e-300, 1e300, (double)NAN,
                          (double)INFINITY, -(double)INFINITY};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        vspk_io_stop(&io);
        vspk_clock_request_store(s, bad[i], now);
        vspk_io_start(&io, 48000.0, now);
        pair = vspk_io_zero_time_stamp(&io, now);
        CHECK(fabs(ppm(pair.ticks_per_frame, nominal)) < 1e-6);
        // While running they count as none.
        vspk_io_stop(&io);
        vspk_clock_request_store(s, with_ppm(nominal, 10.0), now);
        vspk_io_start(&io, 48000.0, now);
        for (int k = 1; k <= 6; k++) {
            vspk_clock_request_store(s, bad[i], now);
            pair = next_period(&io, &now);
            CHECK(fabs(ppm(pair.ticks_per_frame, nominal) - fmax(0.0, 10.0 - 2.0 * k)) < 0.001);
        }
    }

    // An old request is not taken at a start.
    vspk_io_stop(&io);
    vspk_clock_request_store(s, with_ppm(nominal, 100.0), now);
    now += (uint64_t)(3.1 * tps);
    vspk_io_start(&io, 48000.0, now);
    pair = vspk_io_zero_time_stamp(&io, now);
    CHECK(fabs(ppm(pair.ticks_per_frame, nominal)) < 1e-6);
    vspk_io_stop(&io);

    // After a rate change the request for the old rate does not count, one for the new does.
    vspk_clock_request_store(s, with_ppm(nominal, 100.0), now);
    vspk_io_start(&io, 44100.0, now);
    pair = vspk_io_zero_time_stamp(&io, now);
    CHECK(fabs(ppm(pair.ticks_per_frame, tps / 44100.0)) < 1e-6);
    CHECK(load_timeline(s).sample_rate == 44100.0);
    vspk_clock_request_store(s, with_ppm(tps / 44100.0, -30.0), now);
    vspk_io_start(&io, 44100.0, now);
    pair = vspk_io_zero_time_stamp(&io, now);
    CHECK(fabs(ppm(pair.ticks_per_frame, tps / 44100.0) + 30.0) < 0.001);
    vspk_io_stop(&io);
    free_link(vspk_io_replace_link(&io, NULL, false, now));
}

// ------------------------------------------------------------------------------------------------
// Time line and writer

// A simulated HAL: samples at the nominal rate from the start, a clock of 24 MHz.
typedef struct {
    vspk_io io;
    vspk_link *link;
    vspk_shared *s;
    double rate;
    uint64_t start;       // host time of sample 0
    uint64_t cycles, gaps, drops;
} hal;

#define TICKS_PER_SECOND 24e6

static uint64_t host_of(const hal *h, int64_t sample) {
    return h->start + (uint64_t)llround((double)sample * (TICKS_PER_SECOND / h->rate));
}

static void hal_start(hal *h, double rate, uint64_t now) {
    h->rate = rate;
    h->start = now;
    vspk_io_start(&h->io, rate, now);
}

static hal *new_hal(double rate, uint64_t now) {
    hal *h = calloc(1, sizeof *h);
    CHECK(h);
    vspk_io_init(&h->io, TICKS_PER_SECOND);
    h->link = new_link(now);
    h->s = h->link->shared;
    CHECK(vspk_io_replace_link(&h->io, h->link, false, now) == NULL);
    hal_start(h, rate, now + 1000);
    return h;
}

static void free_hal(hal *h) {
    vspk_io_stop(&h->io);
    CHECK(vspk_io_replace_link(&h->io, NULL, false, host_of(h, 0)) == h->link);
    CHECK(vspk_io_drained(&h->io));
    free_link(h->link);
    free(h);
}

// The content that belongs to a sample; never 0.
static float mark(int64_t sample, uint32_t channel) {
    return (float)(((uint64_t)sample * VSPK_CHANNELS + channel) & 0x7FFFFF) + 1.0f;
}

// Writes the content of `sample` and the following ones with these times.
static void write_marked(vspk_io *io, double sample_time, uint64_t host_time, int64_t sample,
                         uint32_t frames) {
    static float block[(VSPK_RING_FRAMES + 1000) * VSPK_CHANNELS];
    CHECK(frames <= VSPK_RING_FRAMES + 1000);
    for (uint32_t f = 0; f < frames; f++)
        for (uint32_t c = 0; c < VSPK_CHANNELS; c++)
            block[f * VSPK_CHANNELS + c] = mark(sample + f, c);
    vspk_io_write(io, sample_time, host_time, block, frames);
}

// What the HAL normally does: a time stamp now and then, and blocks with matching times.
static void hal_write(hal *h, int64_t sample, uint32_t frames) {
    vspk_io_zero_time_stamp(&h->io, host_of(h, sample));
    write_marked(&h->io, (double)sample, host_of(h, sample), sample, frames);
    h->cycles++;
}

static void check_statistics(hal *h) {
    const vspk_io_statistics t = vspk_io_read_statistics(&h->io);
    CHECK(t.cycles == h->cycles);
    CHECK(t.gap_frames == h->gaps);
    CHECK(t.dropped_frames == h->drops);
    CHECK(vspk_load_u64(&h->s->driver.io_cycles) == h->cycles);
    CHECK(vspk_load_u64(&h->s->driver.gap_frames) == h->gaps);
    CHECK(vspk_load_u64(&h->s->driver.dropped_frames) == h->drops);
}

// The frames of these samples must be readable where the time line says, with their content or,
// if `silent`, with silence.
static void check_frames_at(int line, const vspk_shared *s, int64_t sample, uint32_t frames,
                            bool silent) {
    const vspk_timeline t = load_timeline(s);
    float *out = malloc(((size_t)frames + 1) * VSPK_CHANNELS * sizeof *out);
    CHECK(out);
    const vspk_ring_read_result r =
        vspk_ring_read(s, vspk_timeline_position(&t, sample), out, frames);
    bool good = r.lost == 0 && r.late == 0;
    for (uint32_t f = 0; f < frames; f++)
        for (uint32_t c = 0; c < VSPK_CHANNELS; c++)
            good = good && out[f * VSPK_CHANNELS + c] == (silent ? 0.0f : mark(sample + f, c));
    if (!good) {
        fprintf(stderr, "called from line %d: sample %lld, %u frames, %u lost, %u late\n", line,
                (long long)sample, frames, r.lost, r.late);
        CHECK(good);
    }
    free(out);
}
#define check_frames(...) check_frames_at(__LINE__, __VA_ARGS__)

static uint64_t write_end(const vspk_shared *s) { return vspk_load_u64(&s->positions.write_end); }

static void test_timeline(void) {
    const double rates[] = {48000.0, 44100.0, 192000.0, 8000.0, 384000.0};
    uint64_t now = 77000000000;
    uint64_t last_start = 0;
    uint64_t last_position = 0;
    vspk_shared *s = new_shared();
    fill_driver_fields(s);
    // The memory outlives drivers: each finds what the last one left.
    for (int driver = 0; driver < 4; driver++) {
        vspk_io io;
        vspk_io_init(&io, TICKS_PER_SECOND);
        vspk_link *link = link_of(s, now);
        vspk_timeline t;
        CHECK(vspk_timeline_load(s, &t) == VSPK_LOAD_NONE);
        CHECK(vspk_io_replace_link(&io, link, false, now) == NULL);
        CHECK(vspk_load_u32(&s->driver.io_running) == 0);
        CHECK(vspk_timeline_load(s, &t) == VSPK_LOAD_NONE);

        for (int start = 0; start < 20; start++) {
            const double rate = rates[start % 5];
            // Now and then twice without a stop, as after a change of the rate.
            if (start % 3 != 0) vspk_io_stop(&io);
            CHECK(vspk_load_u32(&s->driver.io_running) == (start == 0 || start % 3 != 0 ? 0 : 1));
            const uint64_t end = write_end(s);
            CHECK(end >= last_position);
            vspk_io_start(&io, rate, now);

            // The record is there before the first time stamp.
            CHECK(vspk_load_u32(&s->driver.io_running) == 1);
            t = load_timeline(s);
            CHECK(t.start > last_start);
            last_start = t.start;
            CHECK(t.sample_rate == rate);
            CHECK(t.start_position >= end);
            CHECK(t.start_sample == 0 && t.anchor_sample == 0 && t.anchor_host == now);
            CHECK(fabs(ppm(t.host_ticks_per_frame, TICKS_PER_SECOND / rate)) < 1e-6);

            const uint64_t started = now;
            for (int i = 0; i < 5; i++) {
                const vspk_clock_pair pair = i == 0 ? vspk_io_zero_time_stamp(&io, now)
                                                    : next_period(&io, &now);
                CHECK(pair.sample == i * PERIOD);
                check_anchor(s, pair);
                const vspk_timeline moved = load_timeline(s);
                CHECK(moved.start == t.start && moved.start_position == t.start_position);
                CHECK(moved.start_sample == t.start_sample && moved.sample_rate == rate);

                // Asked again within the period: the same pair.
                const vspk_clock_pair again = vspk_io_zero_time_stamp(&io, now + 100);
                CHECK(again.sample == pair.sample && again.host == pair.host);
                CHECK(again.ticks_per_frame == pair.ticks_per_frame);
                write_marked(&io, (double)(i * PERIOD), pair.host, i * PERIOD, BLOCK);
                check_frames(s, i * PERIOD, BLOCK, false);
            }
            CHECK(now > started);
            last_position = write_end(s);
            CHECK(last_position == t.start_position + 4 * PERIOD + BLOCK);
            now += 1000;
        }
        vspk_io_stop(&io);
        CHECK(vspk_load_u32(&s->driver.io_running) == 0);
        CHECK(vspk_io_replace_link(&io, NULL, false, now) == link);
        CHECK(vspk_io_drained(&io));
        free(link);
        // Something the driver has crashed in: a record half written, a range announced.
        vspk_store_u64(&s->driver.timeline_seq, vspk_load_u64(&s->driver.timeline_seq) + 1);
        vspk_store_u64(&s->positions.write_begin, last_position + BLOCK);
        now += 24000000;
    }
    free(s);
}

static void test_writer(void) {
    hal *h = new_hal(48000.0, 90000000000);
    const vspk_timeline t = load_timeline(h->s);

    // The first cycle comes about 10 ms after the start. The time before it is not a gap.
    int64_t p = 480;
    hal_write(h, p, BLOCK);
    check_frames(h->s, 0, 480, true);
    check_frames(h->s, p, BLOCK, false);
    check_statistics(h);
    p += BLOCK;
    for (int i = 0; i < 200; i++, p += BLOCK) hal_write(h, p, BLOCK);
    check_frames(h->s, p - VSPK_RING_FRAMES, VSPK_RING_FRAMES, false);
    CHECK(write_end(h->s) == t.start_position + (uint64_t)p);
    CHECK(vspk_load_u64(&h->s->positions.write_begin) == write_end(h->s));
    check_statistics(h);
    CHECK(vspk_io_read_statistics(&h->io).host_offset == 0);
    CHECK(vspk_io_read_statistics(&h->io).largest_error < 0.1);

    // Skipped cycles become silence.
    hal_write(h, p + 5000, BLOCK);
    h->gaps += 5000;
    check_frames(h->s, p - BLOCK, BLOCK, false);
    check_frames(h->s, p, 5000, true);
    check_frames(h->s, p + 5000, BLOCK, false);
    p += 5000 + BLOCK;
    check_statistics(h);

    // Jumps of a ring and more, after which writing goes on (F-9).
    const uint32_t jumps[] = {VSPK_RING_FRAMES, VSPK_RING_FRAMES + 1, 1000000};
    for (size_t i = 0; i < 3; i++) {
        hal_write(h, p + jumps[i], BLOCK);
        h->gaps += jumps[i];
        p += jumps[i] + BLOCK;
        check_frames(h->s, p - VSPK_RING_FRAMES, VSPK_RING_FRAMES - BLOCK, true);
        check_frames(h->s, p - BLOCK, BLOCK, false);
        hal_write(h, p, BLOCK);
        p += BLOCK;
        check_frames(h->s, p - 2 * BLOCK, 2 * BLOCK, false);
        check_statistics(h);
    }

    // Jumps back: what has been written stays, only new frames are added.
    vspk_io_zero_time_stamp(&h->io, host_of(h, p));
    write_marked(&h->io, (double)(p - 100), host_of(h, p - 100), p - 100 + 7777777, BLOCK);
    h->cycles++;
    h->drops += 100;
    check_frames(h->s, p - 100, 100, false);
    CHECK(write_end(h->s) == t.start_position + (uint64_t)(p + BLOCK - 100));
    p += BLOCK - 100;
    check_statistics(h);
    hal_write(h, p, BLOCK);
    p += BLOCK;
    write_marked(&h->io, (double)(p - 3000), host_of(h, p - 3000), 0, BLOCK);
    h->cycles++;
    h->drops += BLOCK;
    check_frames(h->s, p - BLOCK, BLOCK, false);
    CHECK(write_end(h->s) == t.start_position + (uint64_t)p);
    check_statistics(h);

    // Neither has touched the time line.
    const vspk_timeline after = load_timeline(h->s);
    CHECK(after.start == t.start && after.start_position == t.start_position);

    // A block of a whole ring, one without frames, and one longer than the ring. The specification
    // does not say what becomes of the last; it must only not harm the following ones.
    hal_write(h, p, VSPK_RING_FRAMES);
    p += VSPK_RING_FRAMES;
    check_frames(h->s, p - VSPK_RING_FRAMES, VSPK_RING_FRAMES, false);
    check_statistics(h);
    vspk_io_write(&h->io, (double)p, host_of(h, p), NULL, 0);
    CHECK(write_end(h->s) == t.start_position + (uint64_t)p);
    hal_write(h, p, VSPK_RING_FRAMES + 1000);
    p += VSPK_RING_FRAMES + 1000;
    hal_write(h, p, BLOCK);
    check_frames(h->s, p, BLOCK, false);
    p += BLOCK;

    // The next start begins above everything written, also if it has another rate. Its first gap
    // does not count, while the counters go on.
    const uint64_t gaps = vspk_io_read_statistics(&h->io).gap_frames;
    const uint64_t end = write_end(h->s);
    const uint64_t now = host_of(h, p) + 12345;
    vspk_io_stop(&h->io);
    hal_start(h, 44100.0, now);
    CHECK(load_timeline(h->s).start_position >= end);
    hal_write(h, 441, BLOCK);
    check_frames(h->s, 0, 441, true);
    check_frames(h->s, 441, BLOCK, false);
    CHECK(vspk_io_read_statistics(&h->io).gap_frames == gaps);
    free_hal(h);
}

// The HAL counts its samples from somewhere else than the clock.
static void test_sample_origin(void) {
    const int64_t offsets[] = {0, 1000000, -300000, INT64_C(1) << 40, 0};
    hal *h = new_hal(48000.0, 40000000000);
    for (size_t i = 0; i < 5; i++) {
        const int64_t offset = offsets[i];
        for (int64_t p = 480; p < 480 + 50 * BLOCK; p += BLOCK) {
            vspk_io_zero_time_stamp(&h->io, host_of(h, p));
            write_marked(&h->io, (double)(p + offset), host_of(h, p), p, BLOCK);
            check_frames(h->s, p, BLOCK, false);
        }
        check_frames(h->s, 0, 480, true);
        const vspk_io_statistics t = vspk_io_read_statistics(&h->io);
        CHECK(t.host_offset == offset);
        CHECK(t.largest_error < 0.1);
        CHECK(t.gap_frames == 0 && t.dropped_frames == 0);
        // It is found anew at every start.
        vspk_io_stop(&h->io);
        hal_start(h, 48000.0, host_of(h, 100 * BLOCK));
    }
    free_hal(h);
}

// The origin changes while IO runs: the sample time jumps, the host time does not.
static void test_origin_change(void) {
    hal *h = new_hal(48000.0, 40000000000);
    const int64_t offsets[] = {0, 100000, 100300, -50000, 0};  // changes of more than 5 ms
    int64_t p = 480;
    for (size_t i = 0; i < 5; i++) {
        for (int k = 0; k < 50; k++, p += BLOCK) {
            vspk_io_zero_time_stamp(&h->io, host_of(h, p));
            write_marked(&h->io, (double)(p + offsets[i]), host_of(h, p), p, BLOCK);
            h->cycles++;
            check_frames(h->s, p, BLOCK, false);
        }
        CHECK(vspk_io_read_statistics(&h->io).host_offset == offsets[i]);
        check_statistics(h);
    }
    free_hal(h);
}

static void test_unknown_times(void) {
    // Without a sample time the host time says where the block belongs; also in the first cycle.
    for (int first = 0; first < 2; first++) {
        hal *h = new_hal(44100.0, 50000000000);
        for (int64_t p = 441; p < 441 + 60 * BLOCK; p += BLOCK) {
            const bool unknown = first ? p == 441 : (p / BLOCK) % 3 == 1;
            vspk_io_zero_time_stamp(&h->io, host_of(h, p));
            write_marked(&h->io, unknown ? (double)NAN : (double)p, host_of(h, p), p, BLOCK);
            h->cycles++;
            check_frames(h->s, p, BLOCK, false);
        }
        check_statistics(h);
        free_hal(h);
    }

    // Without a host time the sample time does.
    hal *h = new_hal(48000.0, 50000000000);
    for (int64_t p = 480; p < 480 + 60 * BLOCK; p += BLOCK) {
        vspk_io_zero_time_stamp(&h->io, host_of(h, p));
        write_marked(&h->io, (double)p, 0, p, BLOCK);
        h->cycles++;
        check_frames(h->s, p, BLOCK, false);
    }
    check_statistics(h);
    // With neither, nothing may break: the next good block is in its place.
    const int64_t p = 480 + 60 * BLOCK;
    write_marked(&h->io, (double)NAN, 0, 0, BLOCK);
    hal_write(h, p + 4 * BLOCK, BLOCK);
    check_frames(h->s, p + 4 * BLOCK, BLOCK, false);
    free_hal(h);
}

// Host times that are a little off do not move a block: the sample time counts.
static void test_time_jitter(void) {
    hal *h = new_hal(48000.0, 60000000000);
    int64_t p = 480;
    for (int i = 0; i < 100; i++, p += BLOCK) {
        const uint64_t jitter = next_random() % 401;  // up to 0.4 frames either way
        vspk_io_zero_time_stamp(&h->io, host_of(h, p));
        write_marked(&h->io, (double)p + 0.2, host_of(h, p) + jitter - 200, p, BLOCK);
        h->cycles++;
        check_frames(h->s, p, BLOCK, false);
    }
    check_statistics(h);
    CHECK(vspk_io_read_statistics(&h->io).largest_error < 1.0);
    vspk_io_zero_time_stamp(&h->io, host_of(h, p));
    write_marked(&h->io, (double)p, host_of(h, p + 3), p, BLOCK);
    h->cycles++;
    check_frames(h->s, p, BLOCK, false);
    check_statistics(h);
    const double error = vspk_io_read_statistics(&h->io).largest_error;
    CHECK(error > 2.0 && error < 4.0);

    // The error counts since the start.
    vspk_io_stop(&h->io);
    hal_start(h, 48000.0, host_of(h, p + PERIOD));
    hal_write(h, 480, BLOCK);
    CHECK(vspk_io_read_statistics(&h->io).largest_error < 0.1);
    free_hal(h);
}

// Sample times that make no sense: no undefined behavior, and positions still never go back.
static void test_absurd_sample_times(void) {
    const double times[] = {-1.0, -1e6, 1e15, -1e15, 1e19, -1e19, 1e300, -1e300,
                            (double)INFINITY, -(double)INFINITY, (double)NAN};
    for (size_t i = 0; i < sizeof times / sizeof *times; i++)
        for (int first = 0; first < 2; first++)
            for (int host = 0; host < 2; host++) {
                hal *h = new_hal(48000.0, 70000000000);
                if (!first) hal_write(h, 480, BLOCK);
                const uint64_t end = write_end(h->s);
                write_marked(&h->io, times[i], host ? host_of(h, 480 + BLOCK) : 0, 0, BLOCK);
                CHECK(write_end(h->s) >= end);
                vspk_io_read_statistics(&h->io);
                const vspk_clock_pair pair =
                    vspk_io_zero_time_stamp(&h->io, host_of(h, PERIOD) + 10);
                CHECK(pair.sample == PERIOD);
                check_anchor(h->s, pair);
                const uint64_t middle = write_end(h->s);
                write_marked(&h->io, PERIOD, host_of(h, PERIOD), 0, BLOCK);
                CHECK(write_end(h->s) >= middle);
                free_hal(h);
            }
}

static void test_volume(void) {
    uint64_t now = 1000000;
    vspk_io io;
    vspk_io_init(&io, TICKS_PER_SECOND);
    vspk_io_publish_volume(&io, 0.5f, false);  // no memory: nothing to do
    vspk_link *link = new_link(now);
    CHECK(vspk_io_replace_link(&io, link, false, now) == NULL);
    const float gains[] = {0.0f, 1.0f, 0.125f};
    for (uint32_t i = 0; i < 3; i++) {
        vspk_io_publish_volume(&io, gains[i], i % 2 == 1);
        CHECK(vspk_volume_load(link->shared) == gains[i]);
        CHECK(vspk_load_u32(&link->shared->driver.muted) == i % 2);
    }
    free_link(vspk_io_replace_link(&io, NULL, false, now));
}

// ------------------------------------------------------------------------------------------------
// Replacing the memory

static void test_link_init(void) {
    for (int round = 0; round < 8; round++) {
        const uint64_t now = 3000000000 + (uint64_t)round;
        vspk_shared *s = new_shared();
        fill_random(s, sizeof *s);
        // Extreme values, which random ones hardly ever are.
        if (round % 4 == 1) memset(&s->driver, 0xFF, sizeof s->driver);
        if (round % 4 == 2) memset(&s->positions, 0xFF, sizeof s->positions);
        const vspk_broker_block broker = s->broker;
        const vspk_router_block router = s->router;
        vspk_link *link = link_of(s, now);

        CHECK(vspk_load_u32(&s->driver.io_running) == 0);
        CHECK(!vspk_rate_valid(vspk_rate_request_rate(vspk_load_u64(&s->driver.rate_request))));
        CHECK(vspk_load_u64(&s->driver.io_cycles) == 0);
        CHECK(vspk_load_u64(&s->driver.gap_frames) == 0);
        CHECK(vspk_load_u64(&s->driver.dropped_frames) == 0);
        vspk_timeline t;
        CHECK(vspk_timeline_load(s, &t) == VSPK_LOAD_NONE);
        // Positions begin at the host time, whatever was there.
        CHECK(write_end(s) >= now && write_end(s) <= now + 2 * VSPK_RING_FRAMES);
        CHECK(vspk_load_u64(&s->positions.write_begin) == write_end(s));
        for (size_t i = 0; i < VSPK_RING_FRAMES * VSPK_CHANNELS; i++) CHECK(s->ring[i] == 0);

        // The other blocks belong to others.
        CHECK(memcmp(&broker, &s->broker, sizeof broker) == 0);
        CHECK(memcmp(&router, &s->router, sizeof router) == 0);
        free_link(link);
    }
}

// The volume is a field of the driver like the others: until it is published, a reader must not
// find what was in the memory before.
static void test_link_init_volume(void) {
    vspk_shared *s = new_shared();
    memset(&s->driver, 0xFF, sizeof s->driver);
    vspk_link *link = link_of(s, 3000000000);
    const float gain = vspk_bits_f32(vspk_load_u32(&s->driver.volume_gain));
    CHECK(gain >= 0.0f && gain <= 1.0f);
    CHECK(vspk_load_u32(&s->driver.muted) <= 1);
    free_link(link);
}

static void test_replace_running(void) {
    hal *h = new_hal(48000.0, 80000000000);
    int64_t p = 480;
    for (int i = 0; i < 100; i++, p += BLOCK) hal_write(h, p, BLOCK);
    vspk_timeline old = load_timeline(h->s);

    for (int round = 0; round < 6; round++) {
        // Sometimes there is no memory for a while.
        const uint64_t now = host_of(h, p);
        const bool pause = round % 2 == 1;
        vspk_link *previous = h->link;
        if (pause) {
            CHECK(vspk_io_replace_link(&h->io, NULL, true, now) == previous);
            CHECK(vspk_io_acquire_link(&h->io) == NULL);
            vspk_io_release_link(&h->io);
            for (int i = 0; i < 100; i++, p += BLOCK) hal_write(h, p, BLOCK);
            vspk_io_read_statistics(&h->io);
            vspk_io_publish_volume(&h->io, 1.0f, true);
        }
        const vspk_clock_pair before = vspk_io_zero_time_stamp(&h->io, host_of(h, p));
        vspk_link *link = new_link(host_of(h, p));
        CHECK(vspk_io_replace_link(&h->io, link, true, host_of(h, p)) == (pause ? NULL : previous));
        CHECK(vspk_io_drained(&h->io));
        uint8_t *copy = malloc(sizeof(vspk_shared));
        CHECK(copy);
        memcpy(copy, previous->shared, sizeof(vspk_shared));
        h->link = link;
        h->s = link->shared;

        // Nothing but the next time stamp publishes the time line, in the middle of a period too.
        vspk_timeline t;
        CHECK(vspk_load_u32(&h->s->driver.io_running) == 1);
        CHECK(vspk_timeline_load(h->s, &t) == VSPK_LOAD_NONE);
        if (round >= 4) {
            write_marked(&h->io, (double)p, host_of(h, p), p, BLOCK);
            CHECK(vspk_timeline_load(h->s, &t) == VSPK_LOAD_NONE);
            p += BLOCK;
        }
        const uint64_t end = write_end(h->s);
        const vspk_clock_pair pair = vspk_io_zero_time_stamp(&h->io, host_of(h, p));
        CHECK(pair.sample == before.sample || pair.sample == before.sample + PERIOD);
        CHECK(distance(pair.host, host_of(h, pair.sample)) <= 1);
        check_anchor(h->s, pair);
        t = load_timeline(h->s);
        CHECK(t.start > old.start);
        CHECK(t.sample_rate == 48000.0);
        if (round < 4) CHECK(t.start_position >= end);

        // The sound goes on in the new memory, in the right place.
        const uint64_t cycles = vspk_io_read_statistics(&h->io).cycles;
        CHECK(cycles == (round >= 4 ? 1 : 0));
        for (int i = 0; i < 100; i++, p += BLOCK) {
            hal_write(h, p, BLOCK);
            check_frames(h->s, p, BLOCK, false);
        }
        check_frames(h->s, p - VSPK_RING_FRAMES, VSPK_RING_FRAMES, false);
        CHECK(vspk_io_read_statistics(&h->io).cycles == cycles + 100);
        CHECK(vspk_io_read_statistics(&h->io).gap_frames == 0);
        CHECK(vspk_io_read_statistics(&h->io).dropped_frames == 0);
        const vspk_timeline later = load_timeline(h->s);
        CHECK(later.start == t.start && later.start_position == t.start_position);
        old = t;

        CHECK(memcmp(copy, previous->shared, sizeof(vspk_shared)) == 0);
        free(copy);
        free_link(previous);
    }

    // A start before the next time stamp takes its place.
    vspk_link *previous = h->link;
    const uint64_t now = host_of(h, p);
    h->link = new_link(now);
    h->s = h->link->shared;
    CHECK(vspk_io_replace_link(&h->io, h->link, true, now) == previous);
    vspk_io_stop(&h->io);
    hal_start(h, 44100.0, now + 5000);
    const vspk_timeline t = load_timeline(h->s);
    CHECK(t.start > old.start && t.sample_rate == 44100.0 && t.anchor_host == now + 5000);
    vspk_io_zero_time_stamp(&h->io, now + 6000);
    CHECK(load_timeline(h->s).start == t.start);
    free_link(previous);
    free_hal(h);
}

static void test_replace_stopped(void) {
    hal *h = new_hal(48000.0, 80000000000);
    hal_write(h, 480, BLOCK);
    const vspk_timeline old = load_timeline(h->s);
    const uint64_t now = host_of(h, 100000);
    vspk_io_stop(&h->io);
    vspk_link *previous = h->link;
    h->link = new_link(now);
    h->s = h->link->shared;
    CHECK(vspk_io_replace_link(&h->io, h->link, false, now) == previous);
    CHECK(vspk_io_drained(&h->io));
    free_link(previous);
    vspk_timeline t;
    CHECK(vspk_load_u32(&h->s->driver.io_running) == 0);
    CHECK(vspk_timeline_load(h->s, &t) == VSPK_LOAD_NONE);

    hal_start(h, 48000.0, now + 1000);
    t = load_timeline(h->s);
    CHECK(t.start > old.start);
    CHECK(vspk_load_u32(&h->s->driver.io_running) == 1);
    vspk_io_zero_time_stamp(&h->io, now + 2000);
    CHECK(load_timeline(h->s).start == t.start);  // one start, not two
    hal_write(h, 480, BLOCK);
    check_frames(h->s, 480, BLOCK, false);
    CHECK(vspk_io_read_statistics(&h->io).cycles == 1);
    free_hal(h);
}

static void test_use_count(void) {
    vspk_io io;
    vspk_io_init(&io, TICKS_PER_SECOND);
    CHECK(vspk_io_drained(&io));
    vspk_link *link = new_link(1000);
    CHECK(vspk_io_replace_link(&io, link, false, 1000) == NULL);
    CHECK(vspk_io_acquire_link(&io) == link);
    CHECK(vspk_io_acquire_link(&io) == link);
    CHECK(vspk_io_replace_link(&io, NULL, false, 2000) == link);
    CHECK(!vspk_io_drained(&io));
    vspk_io_release_link(&io);
    CHECK(!vspk_io_drained(&io));
    vspk_io_release_link(&io);
    CHECK(vspk_io_drained(&io));
    free_link(link);
}

// Another process writes nonsense into all of the memory while IO runs.
static void test_garbage(void) {
    hal *h = new_hal(48000.0, 60000000000);
    const double nominal = TICKS_PER_SECOND / 48000.0;
    const vspk_timeline start = load_timeline(h->s);
    uint64_t now = h->start;
    for (int round = 0; round < 300; round++) {
        fill_random(h->s, sizeof *h->s);
        if (round % 3 == 1) {  // more likely to look valid
            vspk_store_u64(&h->s->router.clock_request_time, now + 1);
            vspk_store_u64(&h->s->positions.write_end, 0);
        }
        if (round % 3 == 2) memset(h->s, round % 2 ? 0xFF : 0, sizeof *h->s);
        const vspk_broker_block broker = h->s->broker;
        const vspk_router_block router = h->s->router;

        // None of the random requests is near the nominal rate.
        const vspk_clock_pair pair = next_period(&h->io, &now);
        CHECK(pair.sample == (int64_t)(round + 1) * PERIOD);
        CHECK(fabs(ppm(pair.ticks_per_frame, nominal)) < 1e-6);
        check_anchor(h->s, pair);  // the record is good again
        CHECK(load_timeline(h->s).start == start.start);
        CHECK(load_timeline(h->s).start_position == start.start_position);

        write_marked(&h->io, (double)pair.sample, pair.host, pair.sample, BLOCK);
        h->cycles++;
        if (round > 0) h->gaps += PERIOD - BLOCK;
        check_frames(h->s, pair.sample, BLOCK, false);
        CHECK(vspk_load_u64(&h->s->positions.write_begin) == write_end(h->s));
        check_statistics(h);
        CHECK(memcmp(&broker, &h->s->broker, sizeof broker) == 0);
        CHECK(memcmp(&router, &h->s->router, sizeof router) == 0);
    }
    free_hal(h);
}

// ------------------------------------------------------------------------------------------------
// Threads

#define THREAD_SECONDS 2.0   // at least; on a busy machine as long as the progress below takes
#define LIMIT_SECONDS  60.0  // longer than any load explains: something hangs
#define THREAD_RATE    48000.0
#define SPEED          20.0  // simulated time runs faster, so that there are more periods

static struct {
    vspk_io io;
    double ticks_per_second;
    uint64_t start;
    uint32_t stop;
    uint64_t stamps, periods, writes;  // progress, updated while the threads run
} shared_test;

static uint64_t real_time(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }

static bool stopped(void) { return __atomic_load_n(&shared_test.stop, __ATOMIC_RELAXED) != 0; }

static void count(uint64_t *progress) { __atomic_fetch_add(progress, 1, __ATOMIC_RELAXED); }
static uint64_t counted(const uint64_t *progress) {
    return __atomic_load_n(progress, __ATOMIC_RELAXED);
}

static double seconds_since(uint64_t begin) { return (double)(real_time() - begin) * 1e-9; }

static void *stamp_main(void *context) {
    (void)context;
    const double nominal = shared_test.ticks_per_second / THREAD_RATE;
    int64_t last_sample = 0;
    uint64_t stamps = 0;
    while (!stopped()) {
        const uint64_t now = real_time();
        const vspk_clock_pair pair = vspk_io_zero_time_stamp(&shared_test.io, now);
        CHECK(pair.sample % PERIOD == 0 && pair.sample >= last_sample);
        // No router asks for anything, so each pair is known.
        CHECK(fabs(ppm(pair.ticks_per_frame, nominal)) < 1e-6);
        const double exact = (double)pair.sample * nominal;
        CHECK(fabs((double)(pair.host - shared_test.start) - exact) <= 1.001);
        if (pair.sample != last_sample) count(&shared_test.periods);
        last_sample = pair.sample;
        if (++stamps % 16 == 0) usleep(20);
    }
    __atomic_fetch_add(&shared_test.stamps, stamps, __ATOMIC_RELAXED);
    return NULL;
}

static void *write_main(void *context) {
    (void)context;
    const double nominal = shared_test.ticks_per_second / THREAD_RATE;
    int64_t p = BLOCK;
    while (!stopped()) {
        const double elapsed = (double)(real_time() - shared_test.start) / nominal;
        if ((double)p > elapsed) {
            usleep(20);
            continue;
        }
        if (elapsed - (double)p > 8 * BLOCK) p = (int64_t)(elapsed / BLOCK) * BLOCK;  // too slow
        const uint64_t host = shared_test.start + (uint64_t)llround((double)p * nominal);
        write_marked(&shared_test.io, (double)p, host, p, BLOCK);
        p += BLOCK;
        count(&shared_test.writes);
    }
    return NULL;
}

// Reads the newest frames. Each is silence or what belongs at its place.
static uint64_t check_newest(const vspk_shared *s) {
    float out[BLOCK * VSPK_CHANNELS];
    vspk_timeline t;
    if (vspk_timeline_load(s, &t) != VSPK_LOAD_OK) return 0;
    const uint64_t position = write_end(s) - BLOCK;
    if (position < t.start_position) return 0;
    const vspk_ring_read_result r = vspk_ring_read(s, position, out, BLOCK);
    uint64_t good = 0;
    for (uint32_t f = r.lost; f < BLOCK - r.late; f++) {
        const float *frame = &out[f * VSPK_CHANNELS];
        const int64_t sample = vspk_timeline_sample(&t, position + f);
        const bool silent = frame[0] == 0.0f;
        for (uint32_t c = 0; c < VSPK_CHANNELS; c++)
            CHECK(frame[c] == (silent ? 0.0f : mark(sample, c)));
        if (!silent) good++;
    }
    return good;
}

#define POISON 0xA5

static void check_poison(const vspk_shared *s) {
    const uint8_t *bytes = (const uint8_t *)s;
    for (size_t i = 0; i < sizeof *s; i++) CHECK(bytes[i] == POISON);
}

static void test_threads(void) {
    enum { KEPT = 4 };
    vspk_link *poisoned[KEPT] = {NULL};
    shared_test.ticks_per_second = 1e9 / SPEED;
    vspk_io *io = &shared_test.io;
    vspk_io_init(io, shared_test.ticks_per_second);
    vspk_link *current = new_link(real_time());
    CHECK(vspk_io_replace_link(io, current, false, real_time()) == NULL);
    shared_test.start = real_time();
    vspk_io_start(io, THREAD_RATE, shared_test.start);
    uint64_t last_start = load_timeline(current->shared).start;

    pthread_t threads[3];
    CHECK(pthread_create(&threads[0], NULL, stamp_main, NULL) == 0);
    CHECK(pthread_create(&threads[1], NULL, stamp_main, NULL) == 0);
    CHECK(pthread_create(&threads[2], NULL, write_main, NULL) == 0);

    const uint64_t begin = real_time();
    uint64_t replaced = 0, good = 0;
    while (seconds_since(begin) < THREAD_SECONDS || replaced <= 10 || good == 0 ||
           counted(&shared_test.periods) <= 10 || counted(&shared_test.writes) <= 100) {
        CHECK(seconds_since(begin) < LIMIT_SECONDS);
        // Every fifth time there is no memory for a moment, every third is replaced at once.
        vspk_link *next = replaced % 5 == 4 ? NULL : new_link(real_time());
        CHECK(vspk_io_replace_link(io, next, true, real_time()) == current);
        const uint64_t waiting = real_time();
        while (!vspk_io_drained(io)) CHECK(seconds_since(waiting) < LIMIT_SECONDS);
        if (current) {
            memset(current->shared, POISON, sizeof *current->shared);
            free_link(poisoned[replaced % KEPT]);
            poisoned[replaced % KEPT] = current;
        }
        current = next;
        replaced++;

        if (current && replaced % 3 != 0) {
            // The next time stamp publishes a new start.
            vspk_timeline t;
            const uint64_t asked = real_time();
            while (vspk_timeline_load(current->shared, &t) != VSPK_LOAD_OK) {
                CHECK(seconds_since(asked) < LIMIT_SECONDS);
                usleep(20);
            }
            CHECK(t.start > last_start);
            last_start = t.start;
            for (int i = 0; i < 20; i++) {
                usleep(200);
                good += check_newest(current->shared);
            }
            vspk_io_publish_volume(io, 0.5f, replaced % 2 == 0);
            vspk_io_read_statistics(io);
        }
        for (size_t i = 0; i < KEPT; i++)
            if (poisoned[i]) check_poison(poisoned[i]->shared);
    }
    __atomic_store_n(&shared_test.stop, 1, __ATOMIC_RELAXED);
    for (size_t i = 0; i < 3; i++) CHECK(pthread_join(threads[i], NULL) == 0);
    vspk_io_stop(io);
    CHECK(vspk_io_replace_link(io, NULL, false, real_time()) == current);
    CHECK(vspk_io_drained(io));
    for (size_t i = 0; i < KEPT; i++) {
        if (poisoned[i]) check_poison(poisoned[i]->shared);
        free_link(poisoned[i]);
    }
    free_link(current);
    printf("%llu links replaced; %llu time stamps, %llu periods, %llu writes, %llu frames good\n",
           (unsigned long long)replaced, (unsigned long long)shared_test.stamps,
           (unsigned long long)shared_test.periods, (unsigned long long)shared_test.writes,
           (unsigned long long)good);
}

int main(void) {
    test_clock_periods();
    test_clock_rounding();
    test_clock_steps();
    test_clock_late_call();
    test_requests();
    test_timeline();
    test_writer();
    test_sample_origin();
    test_origin_change();
    test_unknown_times();
    test_time_jitter();
    test_absurd_sample_times();
    test_volume();
    test_link_init();
    test_replace_running();
    test_replace_stopped();
    test_use_count();
    test_garbage();
    test_threads();
    test_link_init_volume();
    return 0;
}
