// SPDX-License-Identifier: BSL-1.0
//
// Single-threaded tests of the protocol header. Built as C and as C++.

#include "check.h"

enum { BLOCK = 512 };

// A distinct value for every channel of 2^21 consecutive frames (64 laps of the ring).
static float sample_at(uint64_t position, uint32_t channel) {
    return (float)((position * VSPK_CHANNELS + channel) & 0xFFFFFF) + 1.0f;
}

static void write_block(vspk_shared *s, vspk_ring_writer *w, uint64_t position, uint32_t frames,
                        vspk_ring_write_result expected) {
    float *block = (float *)malloc(((size_t)frames + 1) * VSPK_CHANNELS * sizeof(float));
    CHECK(block);
    for (uint32_t f = 0; f < frames; f++)
        for (uint32_t c = 0; c < VSPK_CHANNELS; c++)
            block[f * VSPK_CHANNELS + c] = sample_at(position + f, c);
    const vspk_ring_write_result r = vspk_ring_write(s, w, position, block, frames);
    free(block);
    CHECK(r.gap == expected.gap);
    CHECK(r.dropped == expected.dropped);
}

static vspk_ring_write_result wrote(uint64_t gap, uint32_t dropped) {
    vspk_ring_write_result r;
    r.gap = gap;
    r.dropped = dropped;
    return r;
}

// Reads and checks: `lost` frames of silence, frames with content (silent in [quiet_from,
// quiet_to)), and `late` frames of silence. Nothing beyond the block may be touched.
static void check_read(const vspk_shared *s, uint64_t position, uint32_t frames, uint32_t lost,
                       uint32_t late, uint64_t quiet_from, uint64_t quiet_to) {
    float *out = (float *)malloc(((size_t)frames + 1) * VSPK_CHANNELS * sizeof(float));
    CHECK(out);
    for (size_t i = 0; i < ((size_t)frames + 1) * VSPK_CHANNELS; i++) out[i] = -7.0f;
    const vspk_ring_read_result r = vspk_ring_read(s, position, out, frames);
    CHECK(r.lost == lost);
    CHECK(r.late == late);
    for (uint32_t f = 0; f < frames; f++) {
        const uint64_t p = position + f;
        const bool silent = f < lost || f >= frames - late || (p >= quiet_from && p < quiet_to);
        for (uint32_t c = 0; c < VSPK_CHANNELS; c++)
            CHECK(out[f * VSPK_CHANNELS + c] == (silent ? 0.0f : sample_at(p, c)));
    }
    for (uint32_t c = 0; c < VSPK_CHANNELS; c++)
        CHECK(out[(size_t)frames * VSPK_CHANNELS + c] == -7.0f);
    free(out);
}

static void test_ring(void) {
    vspk_shared *s = new_shared();
    vspk_ring_writer w;
    vspk_ring_writer_init(s, &w, 1000003);  // not aligned to anything
    const uint64_t start = w.end;
    CHECK(start == 1000003 + VSPK_RING_FRAMES);
    CHECK(vspk_load_u64(&s->positions.write_end) == start);
    check_read(s, start, BLOCK, 0, BLOCK, 0, 0);

    // Consecutive blocks, across the end of the storage, for more than two laps.
    uint64_t p = start;
    for (int i = 0; i < 150; i++, p += BLOCK) {
        write_block(s, &w, p, BLOCK, wrote(0, 0));
        check_read(s, p, BLOCK, 0, 0, 0, 0);
        CHECK(vspk_load_u64(&s->positions.write_begin) == p + BLOCK);
        CHECK(vspk_load_u64(&s->positions.write_end) == p + BLOCK);
    }
    // Partly late, entirely late, far in the future.
    check_read(s, p - 100, BLOCK, 0, BLOCK - 100, 0, 0);
    check_read(s, p, BLOCK, 0, BLOCK, 0, 0);
    check_read(s, p + 1000000, BLOCK, 0, BLOCK, 0, 0);
    // Exactly the oldest frame, partly lost, entirely lost, the whole ring, no frames.
    check_read(s, p - VSPK_RING_FRAMES, BLOCK, 0, 0, 0, 0);
    check_read(s, p - VSPK_RING_FRAMES - 100, BLOCK, 100, 0, 0, 0);
    check_read(s, p - VSPK_RING_FRAMES - BLOCK, BLOCK, BLOCK, 0, 0, 0);
    check_read(s, p - VSPK_RING_FRAMES - 5, VSPK_RING_FRAMES + 10, 5, 5, 0, 0);
    check_read(s, p, 0, 0, 0, 0, 0);

    // A gap becomes silence and leaves the frames before it alone.
    write_block(s, &w, p + 700, BLOCK, wrote(700, 0));
    check_read(s, p - 100, 100 + 700 + BLOCK, 0, 0, p, p + 700);
    p += 700 + BLOCK;

    // A gap of a whole ring or more clears the ring.
    const uint64_t jumps[] = {VSPK_RING_FRAMES, VSPK_RING_FRAMES + 1, 10 * VSPK_RING_FRAMES + 77};
    for (size_t i = 0; i < 3; i++) {
        write_block(s, &w, p + jumps[i], BLOCK, wrote(jumps[i], 0));
        const uint64_t from = p + jumps[i] + BLOCK - VSPK_RING_FRAMES;
        check_read(s, from, VSPK_RING_FRAMES, 0, 0, from, p + jumps[i]);
        p += jumps[i] + BLOCK;
    }

    // Positions never go back: frames written before are dropped, the rest is written.
    write_block(s, &w, p - 100, BLOCK, wrote(0, 100));
    check_read(s, p - 100, BLOCK, 0, 0, 0, 0);
    p += BLOCK - 100;
    write_block(s, &w, p - BLOCK, BLOCK, wrote(0, BLOCK));
    write_block(s, &w, p - 5000, BLOCK, wrote(0, BLOCK));
    CHECK(vspk_load_u64(&s->positions.write_end) == p);

    // A block longer than the ring leaves its end.
    write_block(s, &w, p, VSPK_RING_FRAMES + 1000, wrote(0, 0));
    p += VSPK_RING_FRAMES + 1000;
    check_read(s, p - VSPK_RING_FRAMES - 10, VSPK_RING_FRAMES, 10, 0, 0, 0);

    // A write in progress: its frames are not readable, and those it overwrites are gone.
    vspk_store_u64(&s->positions.write_begin, p + BLOCK);
    check_read(s, p - VSPK_RING_FRAMES, BLOCK + 10, BLOCK, 0, 0, 0);
    check_read(s, p, BLOCK, 0, BLOCK, 0, 0);
    vspk_store_u64(&s->positions.write_begin, p);

    // A null source is silence, also when part of it was written before.
    vspk_ring_write_result r = vspk_ring_write(s, &w, p - 10, NULL, BLOCK);
    CHECK(r.dropped == 10 && r.gap == 0);
    check_read(s, p - 20, BLOCK, 0, 0, p, UINT64_MAX);
    p += BLOCK - 10;

    // A new writer on the same memory, even right where the old one ended, clears it. None of
    // the old frames may look intact, not even half way (write_end is still the old one).
    vspk_ring_writer second;
    vspk_ring_writer_init(s, &second, p);
    CHECK(second.end == p + VSPK_RING_FRAMES);
    check_read(s, p - BLOCK, BLOCK, BLOCK, 0, 0, 0);
    check_read(s, p, VSPK_RING_FRAMES, 0, 0, 0, UINT64_MAX);
    vspk_store_u64(&s->positions.write_end, p);
    check_read(s, p - BLOCK, BLOCK, BLOCK, 0, 0, 0);
    free(s);
}

static void test_garbage_positions(void) {
    vspk_shared *s = new_shared();
    float out[16 * VSPK_CHANNELS];
    const uint64_t values[] = {0, 1, VSPK_RING_FRAMES, UINT64_MAX / 2, UINT64_MAX - 3, UINT64_MAX};
    for (size_t b = 0; b < 6; b++)
        for (size_t e = 0; e < 6; e++)
            for (size_t p = 0; p < 6; p++) {
                vspk_store_u64(&s->positions.write_begin, values[b]);
                vspk_store_u64(&s->positions.write_end, values[e]);
                const vspk_ring_read_result r = vspk_ring_read(s, values[p], out, 16);
                CHECK(r.lost + r.late <= 16);
            }
    free(s);
}

static vspk_timeline example_timeline(void) {
    vspk_timeline t;
    memset(&t, 0, sizeof t);
    t.start = 7;
    t.sample_rate = 48000.0;
    t.start_position = 5000000;
    t.start_sample = 1000;
    t.anchor_sample = 1000 + 16384;
    t.anchor_host = 900000000000;
    t.host_ticks_per_frame = 500.25;
    return t;
}

static void test_timeline(void) {
    vspk_shared *s = new_shared();
    vspk_timeline out;
    memset(&out, 0, sizeof out);
    out.start = 99;
    CHECK(vspk_timeline_load(s, &out) == VSPK_LOAD_NONE);
    CHECK(out.start == 99);

    vspk_record_writer w;
    vspk_record_writer_init(&w, 12345);
    CHECK((w.seq & 1) == 0 && w.seq > 12345);
    vspk_timeline t = example_timeline();
    vspk_timeline_store(s, &w, &t);
    CHECK(vspk_timeline_load(s, &out) == VSPK_LOAD_OK);
    CHECK(memcmp(&t, &out, sizeof t) == 0);

    // A writer that died half way; its successor repairs the record.
    s->driver.timeline_seq |= 1;
    out.start = 99;
    CHECK(vspk_timeline_load(s, &out) == VSPK_LOAD_BUSY);
    CHECK(out.start == 99);
    vspk_record_writer_init(&w, 23456);
    t.start = 8;
    vspk_timeline_store(s, &w, &t);
    CHECK(vspk_timeline_load(s, &out) == VSPK_LOAD_OK && out.start == 8);

    // Invalid records.
    const double bad[] = {0.0, 5e-324, -1.0, (double)NAN, (double)INFINITY, 1e12};
    for (size_t i = 0; i < 6; i++) {
        t = example_timeline();
        t.sample_rate = bad[i];
        vspk_timeline_store(s, &w, &t);
        CHECK(vspk_timeline_load(s, &out) == VSPK_LOAD_NONE);
        t = example_timeline();
        t.host_ticks_per_frame = bad[i];
        vspk_timeline_store(s, &w, &t);
        CHECK(vspk_timeline_load(s, &out) == VSPK_LOAD_NONE);
    }
    t = example_timeline();
    t.start = 0;
    vspk_timeline_store(s, &w, &t);
    CHECK(vspk_timeline_load(s, &out) == VSPK_LOAD_NONE);

    // Conversions, on both sides of the anchor and of the start.
    t = example_timeline();
    CHECK(vspk_timeline_position(&t, 1000) == 5000000);
    CHECK(vspk_timeline_position(&t, 1512) == 5000512);
    CHECK(vspk_timeline_position(&t, 900) == 4999900);
    CHECK(vspk_timeline_sample(&t, 5000512) == 1512);
    CHECK(vspk_timeline_sample(&t, 4999000) == 0);
    CHECK(vspk_timeline_sample(&t, 4998000) == -1000);
    CHECK(vspk_timeline_host_time(&t, t.anchor_sample) == t.anchor_host);
    CHECK(vspk_timeline_host_time(&t, t.anchor_sample + 4) == t.anchor_host + 2001);
    CHECK(vspk_timeline_host_time(&t, t.anchor_sample - 4) == t.anchor_host - 2001);
    CHECK(vspk_timeline_frames_since_anchor(&t, t.anchor_host + 2001) == 4.0);
    CHECK(vspk_timeline_frames_since_anchor(&t, t.anchor_host - 2001) == -4.0);
    // Nonsense must not be undefined behavior.
    t.start_sample = INT64_MIN;
    t.anchor_sample = INT64_MIN;
    t.host_ticks_per_frame = 1e8;
    (void)vspk_timeline_position(&t, INT64_MAX);
    (void)vspk_timeline_host_time(&t, INT64_MAX);
    CHECK(vspk_round_i64((double)NAN) == 0);
    CHECK(vspk_round_i64(2.5) == 3 && vspk_round_i64(-2.5) == -3);
    CHECK(vspk_round_i64(1e300) == INT64_C(1) << 62);
    CHECK(vspk_round_i64(-1e300) == -(INT64_C(1) << 62));
    free(s);
}

static vspk_config example_config(void) {
    vspk_config c;
    memset(&c, 0, sizeof c);
    c.configured = 1;
    c.rate_count = 3;
    c.rates[0] = 44100;
    c.rates[1] = 48000;
    c.rates[2] = 192000;
    c.output_rate = 48000;
    c.latency_frames = 1353;
    return c;
}

static void test_config(void) {
    vspk_config in = example_config(), out;
    CHECK(vspk_config_sanitize(&in, &out));
    CHECK(memcmp(&in, &out, sizeof in) == 0);

    in.rate_count = VSPK_MAX_RATES + 1;
    CHECK(!vspk_config_sanitize(&in, &out));
    in.rate_count = UINT32_MAX;
    CHECK(!vspk_config_sanitize(&in, &out));
    in.rate_count = 0;
    CHECK(!vspk_config_sanitize(&in, &out));
    in = example_config();
    in.configured = 2;
    CHECK(!vspk_config_sanitize(&in, &out));
    in = example_config();
    in.output_rate = 96000;  // not offered
    CHECK(!vspk_config_sanitize(&in, &out));
    in = example_config();
    in.rates[1] = VSPK_MAX_RATE + 1;
    in.output_rate = VSPK_MAX_RATE + 1;
    CHECK(!vspk_config_sanitize(&in, &out));
    CHECK(out.output_rate == 48000 && out.rate_count == 3);  // untouched so far

    in = example_config();
    in.rates[0] = VSPK_MIN_RATE - 1;
    in.rates[2] = 48000;
    in.latency_frames = VSPK_RING_FRAMES + 1;
    CHECK(vspk_config_sanitize(&in, &out));
    CHECK(out.rate_count == 1 && out.rates[0] == 48000 && out.latency_frames == 0);

    in = example_config();
    in.configured = 0;
    CHECK(vspk_config_sanitize(&in, &out));
    CHECK(out.configured == 0 && out.rate_count == 0 && out.output_rate == 0);

    // The saved configuration counts until a router publishes one.
    vspk_shared *s = new_shared();
    CHECK(!vspk_config_load(s, &out));
    vspk_record_writer broker, router;
    vspk_record_writer_init(&broker, 100);
    vspk_record_writer_init(&router, 200);
    in = example_config();
    vspk_saved_config_store(s, &broker, &in);
    CHECK(vspk_config_load(s, &out) && out.output_rate == 48000);
    in.output_rate = 44100;
    vspk_config_store(s, &router, &in);
    CHECK(vspk_config_load(s, &out) && out.output_rate == 44100);
    in.output_rate = 1;
    vspk_config_store(s, &router, &in);
    CHECK(!vspk_config_load(s, &out) && out.output_rate == 44100);
    // Also when a router died while writing.
    s->router.config_seq |= 1;
    CHECK(!vspk_config_load(s, &out));
    CHECK(vspk_saved_config_load(s, &out) && out.output_rate == 48000);
    free(s);
}

static void test_clock_request(void) {
    vspk_shared *s = new_shared();
    const double nominal = 500.0;
    double out = -1.0;
    CHECK(!vspk_clock_request_load(s, 10, 100, nominal, &out));
    vspk_clock_request_store(s, 500.02, 1000);
    CHECK(vspk_clock_request_load(s, 1000, 100, nominal, &out) && out == 500.02);
    CHECK(vspk_clock_request_load(s, 1100, 100, nominal, &out));
    CHECK(vspk_clock_request_load(s, 990, 100, nominal, &out));
    out = -1.0;
    CHECK(!vspk_clock_request_load(s, 1101, 100, nominal, &out));
    CHECK(!vspk_clock_request_load(s, 1, 100, nominal, &out));
    const double bad[] = {500.26, 499.74, 0.0, -500.0, (double)NAN, (double)INFINITY};
    for (size_t i = 0; i < 6; i++) {
        vspk_clock_request_store(s, bad[i], 1000);
        CHECK(!vspk_clock_request_load(s, 1000, 100, nominal, &out));
    }
    CHECK(out == -1.0);
    vspk_clock_request_store(s, 500.24, 1000);
    CHECK(vspk_clock_request_load(s, 1000, 100, nominal, &out));
    free(s);
}

static void test_volume(void) {
    vspk_shared *s = new_shared();
    const float in[] = {0.0f, 0.5f, 1.0f, 1.5f, -0.1f, NAN, INFINITY};
    const float want[] = {0.0f, 0.5f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    for (size_t i = 0; i < 7; i++) {
        vspk_store_u32(&s->driver.volume_gain, vspk_f32_bits(in[i]));
        CHECK(vspk_volume_load(s) == want[i]);
    }
    free(s);
}

static void test_layout(void) {
    vspk_shared *s = new_shared();
    CHECK(vspk_shared_valid(s));
    vspk_store_u32(&s->broker.protocol_version, VSPK_PROTOCOL_VERSION + 1);
    CHECK(!vspk_shared_valid(s));
    memset(&s->broker, 0, sizeof s->broker);
    CHECK(!vspk_shared_valid(s));
    free(s);

    const uint64_t client = vspk_client_pack(99999, 0xFFFFFFFF);
    CHECK(vspk_client_pid(client) == 99999 && vspk_client_generation(client) == 0xFFFFFFFF);
    const uint64_t request = vspk_rate_request_pack(384000, 0x80000001);
    CHECK(vspk_rate_request_rate(request) == 384000);
    CHECK(vspk_rate_request_counter(request) == 0x80000001);
}

int main(void) {
    test_layout();
    test_ring();
    test_garbage_positions();
    test_timeline();
    test_config();
    test_clock_request();
    test_volume();
    puts("ok");
    return 0;
}
