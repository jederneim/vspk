// SPDX-License-Identifier: BSL-1.0
//
// Tests of the decisions about the virtual device: volume curve, following the configuration,
// taking it over.

#include <math.h>

#include "check.h"
#include "device.h"

// ------------------------------------------------------------------------------------------------
// Volume

static bool near(float a, float b, float tolerance) { return fabsf(a - b) <= tolerance; }

static void test_volume_curve(void) {
    CHECK(vspk_volume_to_db(1.0f) == 0.0f);
    CHECK(vspk_volume_to_gain(1.0f) == 1.0f);
    CHECK(vspk_volume_from_db(0.0f) == 1.0f);
    CHECK(near(vspk_volume_to_db(0.5f), -18.0618f, 0.001f));
    CHECK(near(vspk_volume_to_gain(0.5f), 0.125f, 1e-6f));
    CHECK(near(vspk_volume_to_db(0.1f), -60.0f, 0.001f));
    CHECK(near(vspk_volume_to_gain(0.1f), 0.001f, 1e-8f));

    // The lower end, and everything beyond the ends.
    CHECK(vspk_volume_to_db(0.0f) == VSPK_VOLUME_MIN_DB);
    CHECK(vspk_volume_to_gain(0.0f) == 0.0f);
    CHECK(vspk_volume_to_db(0.02f) == VSPK_VOLUME_MIN_DB);  // -102 dB by the formula
    CHECK(vspk_volume_to_gain(0.02f) == 0.0f);
    CHECK(vspk_volume_to_gain(0.0252f) > 0.0f);  // -95.9 dB
    CHECK(vspk_volume_to_gain(vspk_volume_from_db(VSPK_VOLUME_MIN_DB)) == 0.0f);
    CHECK(vspk_volume_to_db(vspk_volume_from_db(VSPK_VOLUME_MIN_DB)) == VSPK_VOLUME_MIN_DB);
    const float beyond[] = {1.001f, 2.0f, 1e30f, INFINITY};
    for (size_t i = 0; i < 4; i++) {
        CHECK(vspk_volume_to_db(beyond[i]) == 0.0f);
        CHECK(vspk_volume_to_db(-beyond[i]) == VSPK_VOLUME_MIN_DB);
        CHECK(vspk_volume_to_gain(beyond[i]) == 1.0f);
        CHECK(vspk_volume_to_gain(-beyond[i]) == 0.0f);
        CHECK(vspk_volume_from_db(beyond[i]) == 1.0f);
        const float low = vspk_volume_from_db(-96.0f * (1.0f + beyond[i]));
        CHECK(low >= 0.0f && vspk_volume_to_db(low) == VSPK_VOLUME_MIN_DB);
        CHECK(vspk_volume_to_gain(low) == 0.0f);
    }
}

static void test_volume_monotonic(void) {
    float last_db = VSPK_VOLUME_MIN_DB, last_gain = 0.0f;
    for (int i = 0; i <= 10000; i++) {
        const float p = (float)i / 10000.0f;
        const float db = vspk_volume_to_db(p);
        const float gain = vspk_volume_to_gain(p);
        CHECK(db >= last_db && db <= VSPK_VOLUME_MAX_DB);
        CHECK(gain >= last_gain && gain <= 1.0f);
        if (db > VSPK_VOLUME_MIN_DB) {
            CHECK(near(db, 60.0f * log10f(p), 0.001f));
            CHECK(near(gain, p * p * p, 1e-6f));
            CHECK(near(vspk_volume_from_db(db), p, 1e-5f));
            // Gain and level say the same.
            CHECK(near(20.0f * log10f(gain), db, 0.001f));
        } else {
            CHECK(gain == 0.0f);
        }
        last_db = db;
        last_gain = gain;
    }
    float last = 0.0f;
    for (int i = 0; i <= 9600; i++) {
        const float db = -96.0f + (float)i / 100.0f;
        const float p = vspk_volume_from_db(db);
        CHECK(p >= last && p <= 1.0f);
        CHECK(near(vspk_volume_to_db(p), db, 0.001f));
        last = p;
    }
}

static void test_volume_nan(void) {
    const float db = vspk_volume_to_db(NAN);
    CHECK(db >= VSPK_VOLUME_MIN_DB && db <= VSPK_VOLUME_MAX_DB);
    const float volume = vspk_volume_from_db(NAN);
    CHECK(volume >= 0.0f && volume <= 1.0f);
    const float gain = vspk_volume_to_gain(NAN);
    CHECK(gain >= 0.0f && gain <= 1.0f);
}

// ------------------------------------------------------------------------------------------------
// Following the configuration

static vspk_config make_config(uint32_t output_rate, uint32_t latency) {
    vspk_config c;
    memset(&c, 0, sizeof c);
    c.configured = 1;
    c.rate_count = 3;
    c.rates[0] = 44100;
    c.rates[1] = 48000;
    c.rates[2] = 96000;
    c.output_rate = output_rate;
    c.latency_frames = latency;
    return c;
}

static bool same(const vspk_config *a, const vspk_config *b) {
    return memcmp(a, b, sizeof *a) == 0;
}

static void update(vspk_follow *f, const vspk_config *config, bool saved, bool router) {
    vspk_follow_input input;
    memset(&input, 0, sizeof input);
    input.config = config;
    input.saved = saved;
    input.router = router;
    vspk_follow_update(f, &input);
}

// The device after it has done what is wanted.
static vspk_device device_like(const vspk_follow *f) {
    vspk_device d;
    vspk_device_init(&d);
    d.present = f->wanted.configured == 1;
    vspk_device_apply(&d, &f->wanted);
    return d;
}

static void test_follow_router(void) {
    vspk_follow f;
    memset(&f, 0, sizeof f);
    update(&f, NULL, false, false);
    CHECK(!f.known);
    update(&f, NULL, false, true);
    CHECK(!f.known);

    // The first configuration counts, with or without a router.
    const vspk_config a = make_config(48000, 1000);
    for (int router = 0; router < 2; router++) {
        memset(&f, 0, sizeof f);
        update(&f, &a, false, router);
        CHECK(f.known && same(&f.wanted, &a));
    }

    // With a router every change counts: rate, latency, list, no output any more.
    const vspk_config b = make_config(44100, 1000);
    const vspk_config c = make_config(44100, 1200);
    vspk_config d = c;
    d.rate_count = 2;
    d.rates[2] = 0;
    vspk_config none;
    memset(&none, 0, sizeof none);
    const vspk_config *changes[] = {&b, &c, &d, &none, &a};
    for (size_t i = 0; i < 5; i++) {
        update(&f, changes[i], false, true);
        CHECK(f.known && same(&f.wanted, changes[i]));
        // An unusable one changes nothing.
        update(&f, NULL, false, true);
        CHECK(f.known && same(&f.wanted, changes[i]));
    }

    // When the router goes, everything stays.
    update(&f, &a, false, false);
    CHECK(same(&f.wanted, &a));
    update(&f, NULL, false, false);
    CHECK(same(&f.wanted, &a));

    // A router that publishes and exits at once: the change still counts.
    update(&f, &b, false, false);
    CHECK(same(&f.wanted, &b));
    update(&f, &none, false, false);
    CHECK(f.wanted.configured == 0);
}

static void test_follow_client(void) {
    vspk_follow f;
    memset(&f, 0, sizeof f);
    const vspk_config a = make_config(48000, 1000);
    update(&f, &a, false, true);
    vspk_device d = device_like(&f);
    CHECK(d.rate == 48000);

    // With a router the request is passed on, and nothing changes here.
    CHECK(vspk_follow_client_rate(&f, &d, 44100, true) == VSPK_RATE_ASK_ROUTER);
    CHECK(same(&f.wanted, &a));

    // Without one the device changes by itself, and keeps the rate.
    update(&f, &a, false, false);
    CHECK(vspk_follow_client_rate(&f, &d, 48000, false) == VSPK_RATE_NOTHING);
    CHECK(same(&f.wanted, &a));
    CHECK(vspk_follow_client_rate(&f, &d, 44100, false) == VSPK_RATE_CHANGE_DEVICE);
    CHECK(f.wanted.output_rate == 44100);
    CHECK(f.wanted.configured == 1 && f.wanted.rate_count == a.rate_count);
    CHECK(memcmp(f.wanted.rates, a.rates, sizeof a.rates) == 0);
    CHECK(vspk_device_differs(&d, &f.wanted));
    d = device_like(&f);
    CHECK(d.rate == 44100);
    update(&f, &a, false, false);
    CHECK(f.wanted.output_rate == 44100);
    update(&f, NULL, false, false);
    CHECK(f.wanted.output_rate == 44100);
    update(&f, &a, false, false);
    CHECK(f.wanted.output_rate == 44100);
    CHECK(vspk_follow_client_rate(&f, &d, 44100, false) == VSPK_RATE_NOTHING);
    CHECK(vspk_follow_client_rate(&f, &d, 96000, false) == VSPK_RATE_CHANGE_DEVICE);
    CHECK(f.wanted.output_rate == 96000);

    // A router that comes back decides again, although its configuration is the same as before.
    update(&f, &a, false, true);
    CHECK(same(&f.wanted, &a));

    // A changed configuration counts without a router too.
    d = device_like(&f);
    update(&f, &a, false, false);
    CHECK(vspk_follow_client_rate(&f, &d, 96000, false) == VSPK_RATE_CHANGE_DEVICE);
    const vspk_config b = make_config(44100, 900);
    update(&f, &b, false, false);
    CHECK(same(&f.wanted, &b));
}

// The configuration has lost a rate, and the device has not followed yet.
static void test_follow_lost_rate(void) {
    for (int router = 0; router < 2; router++) {
        vspk_follow f;
        memset(&f, 0, sizeof f);
        const vspk_config a = make_config(48000, 1000);
        update(&f, &a, false, true);
        const vspk_device d = device_like(&f);
        vspk_config shorter = a;
        shorter.rate_count = 2;
        shorter.rates[2] = 0;
        update(&f, &shorter, false, router);
        CHECK(vspk_device_offers(&d, 96000.0));
        const vspk_rate_action action = vspk_follow_client_rate(&f, &d, 96000, router);
        // A router may be asked all the same: it decides about its output.
        CHECK(action == VSPK_RATE_REFUSE || (router && action == VSPK_RATE_ASK_ROUTER));
        CHECK(same(&f.wanted, &shorter));
    }
}

// VSPK_RATE_NOTHING: "the device has the rate already".
static void test_follow_same_rate(void) {
    vspk_follow f;
    memset(&f, 0, sizeof f);
    const vspk_config a = make_config(48000, 1000);
    update(&f, &a, false, true);
    const vspk_device d = device_like(&f);
    CHECK(vspk_follow_client_rate(&f, &d, 48000, true) == VSPK_RATE_ASK_ROUTER);
    CHECK(vspk_follow_client_rate(&f, &d, 48000, false) == VSPK_RATE_NOTHING);
    CHECK(same(&f.wanted, &a));
}

static void test_follow_saved(void) {
    // Before any router has run: rates as saved, no latency.
    vspk_follow f;
    memset(&f, 0, sizeof f);
    const vspk_config saved = make_config(48000, 0);
    update(&f, &saved, true, false);
    CHECK(f.known && same(&f.wanted, &saved));
    vspk_device d = device_like(&f);
    CHECK(d.latency_frames == 0);
    CHECK(vspk_follow_client_rate(&f, &d, 44100, false) == VSPK_RATE_CHANGE_DEVICE);
    update(&f, &saved, true, false);
    CHECK(f.wanted.output_rate == 44100);

    // The broker restarts after the router has gone. Its saved configuration is the last one
    // without the latency, which is not a change: the client's rate stays.
    memset(&f, 0, sizeof f);
    const vspk_config published = make_config(48000, 1000);
    update(&f, &published, false, true);
    update(&f, &published, false, false);
    d = device_like(&f);
    CHECK(vspk_follow_client_rate(&f, &d, 44100, false) == VSPK_RATE_CHANGE_DEVICE);
    update(&f, &saved, true, false);
    CHECK(f.known && f.wanted.output_rate == 44100);
    update(&f, &saved, true, false);
    CHECK(f.wanted.output_rate == 44100);

    // The latency of the last router stays, unless the output's rate differs (SPEC 4).
    memset(&f, 0, sizeof f);
    update(&f, &published, false, true);
    update(&f, &published, false, false);
    update(&f, &saved, true, false);
    CHECK(same(&f.wanted, &published));

    // A saved one with other rates is a change.
    const vspk_config other = make_config(96000, 0);
    update(&f, &other, true, false);
    CHECK(f.wanted.output_rate == 96000 && f.wanted.rate_count == 3);
    CHECK(f.wanted.latency_frames == 0);
    // So is one that says that no output is configured.
    vspk_config none;
    memset(&none, 0, sizeof none);
    update(&f, &none, true, false);
    CHECK(f.wanted.configured == 0);

    // While a router is attached the saved one counts until the router publishes its own.
    memset(&f, 0, sizeof f);
    update(&f, &published, false, true);
    update(&f, &other, true, true);
    CHECK(f.wanted.output_rate == 96000);
    update(&f, &published, false, true);
    CHECK(same(&f.wanted, &published));
}

// ------------------------------------------------------------------------------------------------
// The device

static void test_init(void) {
    vspk_device d;
    memset(&d, 0xFF, sizeof d);
    vspk_device_init(&d);
    CHECK(!d.present && !d.running && !d.muted);
    CHECK(d.rate == 48000);
    CHECK(d.volume == 1.0f);
    CHECK(d.latency_frames == 0);
    CHECK(d.rate_count >= 1 && d.rate_count <= VSPK_MAX_RATES);
    CHECK(vspk_device_offers(&d, 48000.0));
}

static void test_offers(void) {
    vspk_device d;
    vspk_device_init(&d);
    vspk_config c = make_config(48000, 0);
    vspk_device_apply(&d, &c);
    CHECK(vspk_device_offers(&d, 44100.0));
    CHECK(vspk_device_offers(&d, 48000.0));
    CHECK(vspk_device_offers(&d, 96000.0));
    const double bad[] = {0.0, -48000.0, 47999.0, 48000.5, 88200.0, 1e300, 48000.0 + 4294967296.0,
                          (double)NAN, (double)INFINITY, -(double)INFINITY};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) CHECK(!vspk_device_offers(&d, bad[i]));

    // Rates that the device used to offer do not count, and all places of the list do.
    c.rate_count = 2;
    c.rates[2] = 0;
    vspk_device_apply(&d, &c);
    CHECK(!vspk_device_offers(&d, 96000.0));
    CHECK(!vspk_device_offers(&d, 0.0));
    c.rate_count = VSPK_MAX_RATES;
    for (uint32_t i = 0; i < VSPK_MAX_RATES; i++) c.rates[i] = 8000 * (i + 1);
    vspk_device_apply(&d, &c);
    for (uint32_t i = 0; i < VSPK_MAX_RATES; i++) CHECK(vspk_device_offers(&d, c.rates[i]));
}

static void test_apply(void) {
    vspk_device d;
    vspk_device_init(&d);
    d.present = true;
    d.running = true;
    d.stream_active = false;
    d.volume = 0.25f;
    d.muted = true;
    vspk_config c = make_config(44100, 700);
    CHECK(vspk_device_differs(&d, &c));
    CHECK(vspk_device_apply(&d, &c));
    CHECK(!vspk_device_differs(&d, &c));
    CHECK(d.rate == 44100 && d.latency_frames == 700 && d.rate_count == 3);
    CHECK(memcmp(d.rates, c.rates, 3 * sizeof d.rates[0]) == 0);
    CHECK(!vspk_device_apply(&d, &c));

    // Each part by itself. Only the rate makes apply return true.
    c.output_rate = 48000;
    CHECK(vspk_device_differs(&d, &c));
    CHECK(vspk_device_apply(&d, &c));
    CHECK(!vspk_device_differs(&d, &c) && d.rate == 48000);
    c.latency_frames = 701;
    CHECK(vspk_device_differs(&d, &c));
    CHECK(!vspk_device_apply(&d, &c));
    CHECK(!vspk_device_differs(&d, &c) && d.latency_frames == 701);
    c.rates[2] = 88200;
    CHECK(vspk_device_differs(&d, &c));
    CHECK(!vspk_device_apply(&d, &c));
    CHECK(!vspk_device_differs(&d, &c) && d.rates[2] == 88200);
    c.rate_count = 2;  // what is left behind the end of the list does not count
    c.rates[2] = 0;
    CHECK(vspk_device_differs(&d, &c));
    CHECK(!vspk_device_apply(&d, &c));
    CHECK(!vspk_device_differs(&d, &c) && d.rate_count == 2);
    c.rate_count = 3;
    c.rates[2] = 192000;
    CHECK(vspk_device_differs(&d, &c));
    CHECK(!vspk_device_apply(&d, &c));
    CHECK(!vspk_device_differs(&d, &c) && d.rates[2] == 192000);

    // What is not in the configuration stays, and does not make a difference.
    CHECK(d.running && !d.stream_active && d.volume == 0.25f && d.muted);
    d.running = false;
    d.stream_active = true;
    d.volume = 1.0f;
    d.muted = false;
    CHECK(!vspk_device_differs(&d, &c));

    // The presence is not taken over.
    CHECK(d.present);
    d.present = false;
    vspk_device_apply(&d, &c);
    CHECK(!d.present);
}

int main(void) {
    test_volume_curve();
    test_volume_monotonic();
    test_volume_nan();
    test_init();
    test_offers();
    test_apply();
    test_follow_router();
    test_follow_client();
    test_follow_saved();
    test_follow_lost_rate();
    test_follow_same_rate();
    return 0;
}
