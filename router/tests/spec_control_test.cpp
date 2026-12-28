// SPDX-License-Identifier: BSL-1.0
//
// The clock control, the latency target and the signal path after the ring against docs/SPEC.md
// 5.2, 5.3 and 5.5, written without knowledge of the implementation.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "check.h"
#include "clock_control.h"
#include "downmix.h"
#include "latency.h"
#include "latency_controller.h"
#include "output_stage.h"
#include "rate_estimator.h"

using namespace vspk;

namespace {

constexpr float kNan = std::numeric_limits<float>::quiet_NaN();
constexpr float kInfinity = std::numeric_limits<float>::infinity();

// xorshift64*
class Random {
public:
    explicit Random(std::uint64_t seed) : state_(seed) {}
    double symmetric() {  // -1 to 1
        state_ ^= state_ >> 12;
        state_ ^= state_ << 25;
        state_ ^= state_ >> 27;
        const std::uint64_t r = state_ * 0x2545F4914F6CDD1Dull;
        return static_cast<double>(r >> 11) / 4503599627370496.0 - 1;
    }

private:
    std::uint64_t state_;
};

// ------------------------------------------------------------------------------------------------
// Latency target (SPEC 5.2)

static_assert(latency_target(512, 73) == 1353u);  // F-16
static_assert(latency_target(512, 100) == 1380u);
static_assert(latency_target(32, 0, 0) == 64u);
// "An output whose target exceeds half the ring is refused."
static_assert(latency_target(8064, 0) == 16384u);
static_assert(!latency_target(8064, 1));
static_assert(!latency_target(0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu));
static_assert(!latency_target(0x80000000u, 0, 0));  // 2^32 must not wrap to 0

// ------------------------------------------------------------------------------------------------
// Rate estimate (SPEC 5.3, F-14)

// An output with its own crystal, seen through time stamps with jitter.
struct Output {
    Output(double ticks_per_second, std::uint32_t nominal, double offset)
        : tps(ticks_per_second),
          rate(nominal),
          ppm(offset),
          base(static_cast<std::uint64_t>(ticks_per_second * 3 * 86400)) {}

    void advance(double seconds) {
        elapsed += seconds;
        sample += seconds * rate * (1 + ppm * 1e-6);
    }
    std::uint64_t host(double error_seconds = 0) const {
        return base + static_cast<std::uint64_t>(std::llround((elapsed + error_seconds) * tps));
    }

    double tps;
    std::uint32_t rate;
    double ppm;
    std::uint64_t base;
    double elapsed = 1;
    double sample = 3.5e9;
};

// Adds one time stamp now and one after each second.
void feed(RateEstimator &e, Output &o, int seconds) {
    for (int i = 0; i < seconds; i++) {
        o.advance(1);
        e.add(o.sample, o.host());
    }
}

// Uniform jitter of +-0.5 ms has a standard deviation of 289 us. The slope of a least-squares line
// through N points a second apart has 289 ppm * sqrt(12 / (N (N^2 - 1))): 2.1 ppm for the whole
// window (N = 61) and 5.8 ppm at 30 s (N = 31); one point fewer adds 3 to 5 %. The mean square over
// 200 runs is known to about 10 %, its root to 5 %. The limits are 1.2 times the deviation for the
// root mean square and 5 times for the largest error. End points alone would give 6.8 ppm.
void test_estimator_noise(double tps, std::uint32_t rate, double ppm) {
    constexpr int kRuns = 200;
    double square_30 = 0;
    double square_60 = 0;
    Random random(static_cast<std::uint64_t>(rate) + static_cast<std::uint64_t>(ppm + 1000));
    for (int run = 0; run < kRuns; run++) {
        RateEstimator e(tps);
        e.reset(rate);
        Output o(tps, rate, ppm);
        for (int second = 0; second <= 90; second++) {
            e.add(o.sample, o.host(0.0005 * random.symmetric()));
            if (second == 31 || second == 90) {
                CHECK(e.offset_ppm().has_value());
                const double error = *e.offset_ppm() - ppm;
                CHECK(std::fabs(error) < (second == 31 ? 28.0 : 11.0));
                (second == 31 ? square_30 : square_60) += error * error;
            }
            o.advance(1);
        }
    }
    CHECK(std::sqrt(square_30 / kRuns) < 7.0);
    CHECK(std::sqrt(square_60 / kRuns) < 2.6);
}

void test_estimator() {
    for (const double ppm : {40.0, -40.0, 200.0, -200.0}) {
        test_estimator_noise(24e6, 48000, ppm);
        test_estimator_noise(1e9, 44100, ppm);
        // Without jitter only rounding remains. Positive: the output runs fast.
        RateEstimator exact(24e6);
        exact.reset(192000);
        Output o(24e6, 192000, ppm);
        feed(exact, o, 70);
        CHECK(std::fabs(*exact.offset_ppm() - ppm) < 0.05);
    }

    // "Used from 30 s on."
    RateEstimator e(24e6);
    e.reset(48000);
    CHECK(!e.offset_ppm());
    CHECK(e.seconds() == 0);
    Output o(24e6, 48000, 40);
    e.add(o.sample, o.host());
    for (int second = 1; second <= 29; second++) {
        feed(e, o, 1);
        CHECK(std::fabs(e.seconds() - second) < 0.01);
        CHECK(!e.offset_ppm());
    }
    feed(e, o, 2);
    CHECK(std::fabs(*e.offset_ppm() - 40) < 0.05);

    // "Over the last 60 s": older time stamps have no influence.
    feed(e, o, 100);
    CHECK(e.seconds() > 58.9 && e.seconds() < 61.1);
    o.ppm = -40;
    feed(e, o, 30);
    CHECK(std::fabs(*e.offset_ppm()) < 39);
    feed(e, o, 32);
    CHECK(std::fabs(*e.offset_ppm() + 40) < 0.05);

    // A few missing seconds that both clocks agree on are no break.
    o.advance(5);
    e.add(o.sample, o.host());
    CHECK(std::fabs(*e.offset_ppm() + 40) < 0.05);

    // A single error below 2 ms is jitter.
    o.advance(1);
    e.add(o.sample, o.host(0.0015));
    CHECK(e.offset_ppm().has_value());
    feed(e, o, 1);
    CHECK(e.offset_ppm().has_value());
}

// "A time stamp more than 2 ms away from where the previous one leads starts the estimate over."
void test_estimator_break() {
    for (int kind = 0; kind < 4; kind++) {
        RateEstimator e(24e6);
        e.reset(48000);
        Output o(24e6, 48000, 40);
        feed(e, o, 70);
        CHECK(e.offset_ppm().has_value());
        o.advance(1);
        if (kind == 0) o.elapsed += 0.003;             // stalled for 3 ms
        if (kind == 1) o.elapsed += 0.5;               // for long
        if (kind == 2) o.sample = 0;                   // sample time restarted
        if (kind == 3) o.sample += 0.003 * 48000;      // frames skipped
        e.add(o.sample, o.host());
        CHECK(!e.offset_ppm());
        CHECK(e.seconds() == 0);
        o.ppm = -25;
        feed(e, o, 29);
        CHECK(!e.offset_ppm());
        feed(e, o, 2);
        CHECK(std::fabs(*e.offset_ppm() + 25) < 0.05);

        e.reset(44100);
        CHECK(!e.offset_ppm() && e.seconds() == 0);
    }
}

// More time stamps than one per second change nothing.
void test_estimator_dense() {
    RateEstimator e(1e9);
    e.reset(48000);
    Output o(1e9, 48000, 40);
    e.add(o.sample, o.host());
    for (int i = 0; i < 4; i++) {
        o.advance(0.1);
        e.add(o.sample, o.host());
    }
    CHECK(e.seconds() == 0);  // "ignores one that follows the last by less than half a second"
    for (int i = 0; i < 2000; i++) {
        o.advance(0.1);
        e.add(o.sample, o.host());
    }
    CHECK(e.seconds() > 58.9 && e.seconds() < 61.1);
    CHECK(std::fabs(*e.offset_ppm() - 40) < 0.05);
}

// ------------------------------------------------------------------------------------------------
// Latency controller (SPEC 5.3, F-17)

constexpr std::uint32_t kTarget = 1353;

void test_controller_open_loop() {
    LatencyController c;
    c.configure(48000, kTarget);
    CHECK(c.correction_ppm() == 0);
    CHECK(!c.smoothed_latency());
    // Nothing measured yet: nothing to correct.
    CHECK(c.update(std::nullopt, 1) == 0);

    // 48 frames are 1 ms; in 60 s that is 16.7 ppm. Positive if the latency is below the target.
    for (const double sign : {1.0, -1.0}) {
        c.configure(48000, kTarget);
        for (int i = 0; i < 200; i++) c.update(kTarget - sign * 48, 1);
        CHECK(std::fabs(c.correction_ppm() - sign * 1000.0 / 60) < 0.1);
        CHECK(std::fabs(*c.smoothed_latency() - (kTarget - sign * 48)) < 0.01);
        // "In a second without a measurement the correction stays."
        const double held = c.correction_ppm();
        for (int i = 0; i < 100; i++) CHECK(c.update(std::nullopt, 1) == held);
        CHECK(c.correction_ppm() == held);
        c.reset();
        CHECK(c.correction_ppm() == 0 && !c.smoothed_latency());
        CHECK(c.update(std::nullopt, 1) == 0);
    }

    // "By at most 50 ppm", at any error, from the first update on.
    for (const double error : {1000.0, 1e9}) {
        for (const double sign : {1.0, -1.0}) {
            c.configure(48000, kTarget);
            for (int i = 0; i < 200; i++) {
                const double ppm = c.update(kTarget - sign * error, 1);
                CHECK(std::fabs(ppm) <= LatencyController::kLimitPpm);
                CHECK(ppm * sign >= 0);
            }
            CHECK(std::fabs(c.correction_ppm() - sign * 50) < 1e-9);
        }
    }

    // configure() also resets.
    c.configure(44100, 1000);
    CHECK(c.correction_ppm() == 0 && !c.smoothed_latency());
}

// "Smoothed over 10 s": a step has come through by 1 - 1/e after 10 s. The usual discrete forms of
// the filter lie between 0.61 and 0.65 with one-second steps.
void test_controller_smoothing() {
    for (const double dt : {0.5, 1.0}) {
        LatencyController c;
        c.configure(48000, kTarget);
        for (int i = 0; i < 100; i++) c.update(kTarget, dt);
        CHECK(std::fabs(c.correction_ppm()) < 1e-9);
        for (double t = 0; t < 10; t += dt) c.update(kTarget - 48.0, dt);
        CHECK(c.correction_ppm() > 0.58 * 1000 / 60 && c.correction_ppm() < 0.68 * 1000 / 60);
    }
}

// The loop closed: a virtual device that runs fast by the correction raises the latency.
void test_controller_closed_loop() {
    for (const double sign : {1.0, -1.0}) {
        // 2 ms, within the limit. With both time constants the error after 60 s is 0.30 of the
        // first one, without the smoothing 1/e = 0.37.
        LatencyController c;
        c.configure(48000, kTarget);
        double latency = kTarget + sign * 96;
        for (int t = 1; t <= 400; t++) {
            latency += c.update(latency, 1) * 1e-6 * 48000;
            const double rest = (latency - kTarget) / (sign * 96);
            CHECK(rest > -0.05 && rest <= 1);
            if (t == 60) CHECK(rest > 0.25 && rest < 0.42);
        }
        CHECK(std::fabs(latency - kTarget) < 1);

        // 20 ms, limited: "gains only 3 ms per minute".
        c.configure(48000, kTarget);
        latency = kTarget + sign * 960;
        for (int t = 1; t <= 60; t++) latency += c.update(latency, 1) * 1e-6 * 48000;
        CHECK(std::fabs(std::fabs(latency - kTarget) - (960 - 144)) < 5);
    }
}

// ------------------------------------------------------------------------------------------------
// Clock control (SPEC 5.3)

class FakeStore final : public OffsetStore {
public:
    std::optional<double> load(const std::string &uid, std::uint32_t rate) noexcept override {
        const auto found = values.find({uid, rate});
        if (found == values.end()) return std::nullopt;
        return found->second;
    }
    void save(const std::string &uid, std::uint32_t rate, double ppm) noexcept override {
        values[{uid, rate}] = ppm;
        saves++;
        last = ppm;
        last_uid = uid;
        last_rate = rate;
    }
    std::map<std::pair<std::string, std::uint32_t>, double> values;
    int saves = 0;
    double last = 0;
    std::string last_uid;
    std::uint32_t last_rate = 0;
};

// The control thread's view of a running output: one report per second.
struct Session {
    Session(double tps, std::uint32_t rate, double ppm, OffsetStore *store)
        : output(tps, rate, ppm), control(tps, store), shared(new_shared()) {}
    ~Session() { std::free(shared); }
    Session(const Session &) = delete;
    Session &operator=(const Session &) = delete;

    void play(double latency) {
        playing_latency = latency;
        report.playing = 1;
        report.placement++;
        report.start++;
        report.latency_sum = 0;
        report.latency_count = 0;
    }

    ClockStatus second() {
        output.advance(1);
        report.callbacks += 94;
        report.time_stamps += 94;
        report.output_sample = output.sample;
        report.output_host = output.host();
        if (report.playing) {
            report.latency_sum += 94 * playing_latency;
            report.latency_count += 94;
        }
        return update();
    }

    // A second in which the output does not run: the last report again.
    ClockStatus stopped_second() {
        output.elapsed += 1;
        return update();
    }

    ClockStatus seconds(int n) {
        ClockStatus status;
        for (int i = 0; i < n; i++) status = second();
        return status;
    }

    // Every request must be one that the driver accepts, and equal to the status.
    ClockStatus update() {
        const std::uint64_t now = output.host();
        const ClockStatus s = control.update(report, now);
        const double nominal = output.tps / output.rate;
        vspk_clock_request_store(shared, s.ticks_per_frame, now);
        double loaded = 0;
        CHECK(vspk_clock_request_load(shared, now, 1, nominal, &loaded));
        CHECK(loaded == s.ticks_per_frame);
        // 1 / (1 + x) and 1 - x differ by 0.25 ppm at 500 ppm.
        CHECK(std::fabs((nominal / loaded - 1) * 1e6 - s.request_ppm) < 0.3);
        CHECK(std::fabs(s.correction_ppm) <= LatencyController::kLimitPpm);
        return s;
    }

    Output output;
    ClockControl control;
    vspk_shared *shared;
    RenderReport report;
    double playing_latency = 0;
};

// "Before that: ... the saved offset, else 0 ppm." Then the estimate.
void test_offset_sources() {
    for (const double tps : {24e6, 1e9}) {
        Session none(tps, 48000, 38, nullptr);
        none.control.configure("dac", 48000, kTarget);
        for (int i = 0; i <= 29; i++) {
            const ClockStatus s = none.second();
            CHECK(s.source == OffsetSource::kNone && s.offset_ppm == 0 && s.request_ppm == 0);
            CHECK(s.correction_ppm == 0);
            CHECK(!s.latency_frames);
            CHECK(std::fabs(s.ticks_per_frame / (tps / 48000) - 1) < 1e-12);
        }
        ClockStatus s = none.seconds(2);
        CHECK(s.source == OffsetSource::kMeasured);
        CHECK(std::fabs(s.offset_ppm - 38) < 0.05);
        CHECK(std::fabs(s.request_ppm - 38) < 0.05);
        // The output runs fast, so the virtual device must too: fewer ticks per frame.
        CHECK(std::fabs((tps / 48000 / s.ticks_per_frame - 1) * 1e6 - 38) < 0.05);
    }

    FakeStore store;
    store.values[{"dac", 48000}] = 25;
    store.values[{"dac", 44100}] = -30;
    store.values[{"other", 48000}] = 99;
    Session saved(24e6, 48000, 38, &store);
    saved.control.configure("dac", 48000, kTarget);
    for (int i = 0; i <= 29; i++) {
        const ClockStatus s = saved.second();
        CHECK(s.source == OffsetSource::kSaved && s.offset_ppm == 25);
        CHECK(std::fabs(s.request_ppm - 25) < 1e-9);
    }
    const ClockStatus s = saved.seconds(2);
    CHECK(s.source == OffsetSource::kMeasured && std::fabs(s.offset_ppm - 38) < 0.05);

    // Another device or rate has its own offset, and none is not the last one's.
    saved.control.configure("other", 48000, kTarget);
    CHECK(saved.second().offset_ppm == 99);
    saved.control.configure("third", 48000, kTarget);
    const ClockStatus third = saved.second();
    CHECK(third.offset_ppm == 0 && third.source == OffsetSource::kNone);
    Session slower(24e6, 44100, 0, &store);
    slower.control.configure("dac", 44100, kTarget);
    CHECK(slower.second().offset_ppm == -30);
}

// "Offsets beyond 500 ppm are not used", nor what is not a number.
void test_unusable_offsets() {
    for (const double bad : {std::nan(""), HUGE_VAL, -HUGE_VAL, 1000.0, -1000.0, 501.0, -501.0}) {
        FakeStore store;
        store.values[{"dac", 48000}] = bad;
        Session session(24e6, 48000, 0, &store);
        session.control.configure("dac", 48000, kTarget);
        const ClockStatus s = session.second();
        CHECK(s.source == OffsetSource::kNone && s.offset_ppm == 0 && s.request_ppm == 0);
    }
    for (const double ppm : {700.0, -700.0}) {
        FakeStore store;
        Session session(24e6, 48000, ppm, &store);
        session.control.configure("dac", 48000, kTarget);
        for (int i = 0; i < 100; i++) CHECK(session.second().source != OffsetSource::kMeasured);
        CHECK(store.saves == 0);
    }
}

// Offset and correction together may ask for more than the driver accepts. Session::update checks
// every request with vspk_clock_request_load.
void test_request_limit() {
    for (const double sign : {1.0, -1.0}) {
        for (const double ppm : {460.0, 480.0, 499.0}) {
            FakeStore store;
            store.values[{"dac", 48000}] = sign * ppm;
            Session session(24e6, 48000, sign * ppm, &store);
            session.control.configure("dac", 48000, kTarget);
            session.play(kTarget - sign * 1000);
            const ClockStatus s = session.seconds(100);
            CHECK(std::fabs(s.offset_ppm - sign * ppm) < 0.05);
            CHECK(std::fabs(s.correction_ppm - sign * 50) < 0.05 ||
                  std::fabs(s.request_ppm) > 499);  // it may be the correction that is reduced
            CHECK(s.request_ppm * sign > 499);
        }
    }
}

// "The estimate is saved when it becomes usable and then once a minute."
void test_saving() {
    FakeStore store;
    Session session(24e6, 48000, 38, &store);
    session.control.configure("dac", 48000, kTarget);
    session.seconds(30);
    CHECK(store.saves == 0);
    session.seconds(2);
    CHECK(store.saves == 1);
    CHECK(store.last_uid == "dac" && store.last_rate == 48000);
    CHECK(std::fabs(store.last - 38) < 0.05);
    int last_save = 0;
    for (int i = 1; i <= 600; i++) {
        const int before = store.saves;
        session.second();
        if (store.saves == before) continue;
        CHECK(store.saves == before + 1);
        CHECK(i - last_save >= 58 && i - last_save <= 61);
        last_save = i;
    }
    CHECK(store.saves >= 10 && store.saves <= 12);
    CHECK(std::fabs(store.last - 38) < 0.05);
}

// The offset stays while the output is stopped and after it was started again.
void test_idle_and_restart() {
    FakeStore store;
    Session session(24e6, 48000, 38, &store);
    session.control.configure("dac", 48000, kTarget);
    session.play(kTarget - 48);
    ClockStatus s = session.seconds(200);
    const double offset = s.offset_ppm;
    CHECK(std::fabs(offset - 38) < 0.05);
    CHECK(std::fabs(s.correction_ppm - 1000.0 / 60) < 0.2);
    CHECK(s.latency_frames && std::fabs(*s.latency_frames - (kTarget - 48)) < 0.01);
    CHECK(std::fabs(s.request_ppm - s.offset_ppm - s.correction_ppm) < 1e-6);

    // Callbacks, but nothing measured: the correction stays.
    const double correction = s.correction_ppm;
    for (int i = 0; i < 5; i++) {
        session.report.callbacks += 94;
        s = session.stopped_second();
        CHECK(!s.latency_frames);
        CHECK(s.correction_ppm == correction);
        CHECK(s.offset_ppm == offset);
    }

    // "It returns to 0 when ... IO ends, or the output stops." Then the last report still says that
    // a sound is playing.
    CHECK(session.report.playing == 1);
    s = session.stopped_second();
    CHECK(s.correction_ppm == 0 && s.offset_ppm == offset);
    session.report.playing = 0;
    for (int i = 0; i < 300; i++) {
        s = session.stopped_second();
        CHECK(s.correction_ppm == 0 && s.offset_ppm == offset);
        CHECK(s.source == OffsetSource::kMeasured);
    }

    // Another crystal frequency shows that the measurement starts over and the offset is kept until
    // it is usable again.
    session.control.output_restarted();
    session.output.sample = 0;
    session.output.ppm = 60;
    for (int i = 0; i <= 29; i++) {
        s = session.second();
        CHECK(s.offset_ppm == offset);
        CHECK(s.source != OffsetSource::kNone);
    }
    s = session.seconds(2);
    CHECK(s.source == OffsetSource::kMeasured && std::fabs(s.offset_ppm - 60) < 0.05);

    // A stall that nobody announced must not disturb the offset either.
    session.output.elapsed += 0.050;
    for (int i = 0; i < 100; i++) CHECK(std::fabs(session.second().offset_ppm - 60) < 0.05);
}

// "The last estimate for this device and rate in this run" survives a change of the target alone.
void test_new_target_keeps_the_offset() {
    for (const bool with_store : {false, true}) {
        FakeStore store;
        Session session(24e6, 48000, 38, with_store ? &store : nullptr);
        session.control.configure("dac", 48000, kTarget);
        session.seconds(100);
        session.control.configure("dac", 48000, kTarget + 512);
        const ClockStatus s = session.second();
        CHECK(s.source != OffsetSource::kNone);
        CHECK(std::fabs(s.offset_ppm - 38) < 0.05);
    }
}

// The same, after another device was used in between.
void test_offset_of_an_earlier_device() {
    Session session(24e6, 48000, 38, nullptr);
    session.control.configure("dac", 48000, kTarget);
    session.seconds(100);
    session.control.configure("other", 48000, kTarget);
    CHECK(session.second().offset_ppm == 0);
    session.control.configure("dac", 48000, kTarget);
    const ClockStatus s = session.second();
    CHECK(s.source == OffsetSource::kMeasured && std::fabs(s.offset_ppm - 38) < 0.05);
}

// The latency is the mean since the last update, and a new placement starts from nothing.
void test_latency_mean_and_placement() {
    Session session(24e6, 48000, 0, nullptr);
    session.control.configure("dac", 48000, kTarget);
    session.play(kTarget - 96);
    ClockStatus s = session.seconds(40);
    CHECK(s.correction_ppm > 30);
    session.playing_latency = kTarget - 90;
    s = session.second();
    CHECK(s.latency_frames && std::fabs(*s.latency_frames - (kTarget - 90)) < 0.01);

    // "It returns to 0 when the sound is placed again."
    session.play(kTarget);
    s = session.second();
    CHECK(std::fabs(s.correction_ppm) < 1e-6);
    s = session.seconds(20);
    CHECK(std::fabs(s.correction_ppm) < 1e-6);
    CHECK(s.latency_frames && std::fabs(*s.latency_frames - kTarget) < 0.01);

    // Below the target: the virtual device runs faster.
    session.play(kTarget - 96);
    s = session.seconds(40);
    CHECK(s.request_ppm > 30 && s.ticks_per_frame < 500);
}

// ------------------------------------------------------------------------------------------------
// Downmix (SPEC 5.5)

void test_downmix() {
    // L R C LFE Ls Rs Rls Rrs (F-10). 0.707 may also be the root of 1/2.
    constexpr double kLeft[VSPK_CHANNELS] = {1, 0, 0.707, 0, 0.707, 0, 0.707, 0};
    constexpr double kRight[VSPK_CHANNELS] = {0, 1, 0.707, 0, 0, 0.707, 0, 0.707};
    CHECK(kDefaultDownmixGain == 0.5f);
    for (const double gain : {0.5, 0.25, 1.0}) {
        Downmix custom(static_cast<float>(gain));
        Downmix standard;
        Downmix &d = gain == 0.5 ? standard : custom;
        d.prepare(48000, 64);
        CHECK(d.latency_frames() == 0);
        // Frame c has only channel c set; the last one has all.
        float in[(VSPK_CHANNELS + 1) * VSPK_CHANNELS] = {};
        for (std::size_t c = 0; c < VSPK_CHANNELS; c++) {
            in[c * VSPK_CHANNELS + c] = -0.8f;
            in[VSPK_CHANNELS * VSPK_CHANNELS + c] = 1;
        }
        float out[(VSPK_CHANNELS + 1) * 2];
        std::fill(std::begin(out), std::end(out), 99.0f);
        d.process(in, out, VSPK_CHANNELS + 1);
        for (std::size_t c = 0; c < VSPK_CHANNELS; c++) {
            const double l = static_cast<double>(out[2 * c]);
            const double r = static_cast<double>(out[2 * c + 1]);
            CHECK(std::fabs(l + 0.8 * gain * kLeft[c]) < 2e-4);
            CHECK(std::fabs(r + 0.8 * gain * kRight[c]) < 2e-4);
            if (kLeft[c] == 0) CHECK(l == 0);
            if (kRight[c] == 0) CHECK(r == 0);
        }
        // F-11: 3.12 at the most, so not limited here.
        CHECK(std::fabs(static_cast<double>(out[2 * VSPK_CHANNELS]) - 3.121 * gain) < 5e-4);
        CHECK(std::fabs(static_cast<double>(out[2 * VSPK_CHANNELS + 1]) - 3.121 * gain) < 5e-4);
    }

    // "The input can hold any value": a bad frame leaves its neighbors alone, and LFE is ignored.
    Downmix d;
    float in[3 * VSPK_CHANNELS] = {};
    in[0] = in[2 * VSPK_CHANNELS] = 0.5f;
    for (std::size_t c = 0; c < VSPK_CHANNELS; c++) in[VSPK_CHANNELS + c] = kNan;
    in[3] = kNan;
    in[2 * VSPK_CHANNELS + 3] = kInfinity;
    float out[6];
    d.process(in, out, 3);
    CHECK(out[0] == 0.25f && out[1] == 0 && out[4] == 0.25f && out[5] == 0);
}

// ------------------------------------------------------------------------------------------------
// Volume and limiter (SPEC 5.5)

// The delay is the same for any callback sizes, and forgotten by prepare().
void test_delayed_downmix() {
    for (const double rate : {44100.0, 48000.0, 192000.0}) {
        Downmix plain, delayed(kDefaultDownmixGain, 0.0005);
        CHECK(plain.latency_frames() == 0);
        delayed.prepare(rate, 512);
        const auto delay = static_cast<std::size_t>(std::lround(0.0005 * rate));
        CHECK(delayed.latency_frames() == delay);
        std::vector<float> in(3000 * VSPK_CHANNELS), a(2 * 3000), b(2 * 3000);
        for (std::size_t i = 0; i < in.size(); i++) in[i] = static_cast<float>(i % 1009) / 1009;
        plain.process(in.data(), a.data(), 3000);
        for (int run = 0; run < 2; run++) {
            std::size_t done = 0;
            for (std::uint32_t n = 1; done < 3000; n = n * 3 % 257 + 1) {
                n = std::min(n, static_cast<std::uint32_t>(3000 - done));
                delayed.process(in.data() + done * VSPK_CHANNELS, b.data() + 2 * done, n);
                done += n;
            }
            for (std::size_t f = 0; f < 3000; f++)
                for (std::size_t c = 0; c < 2; c++)
                    CHECK(b[2 * f + c] == (f < delay ? 0 : a[2 * (f - delay) + c]));
            delayed.prepare(rate, 512);
        }
    }
}

void test_limiter() {
    OutputStage stage;
    stage.configure(48000);
    float before[4] = {0.5f, -0.5f, 0.25f, 1.0f};
    stage.process(before, 2);  // "before the first set_gain it plays silence"
    for (const float x : before) CHECK(x == 0);

    const std::uint64_t start = stage.clipped();
    stage.set_gain(1);  // applies at once
    float x[12] = {1.0f,      -1.0f,      1.5f, -1.5f, kNan,  -kNan,
                   kInfinity, -kInfinity, 0,    0.75f, 1e30f, -0.1f};
    stage.process(x, 6);
    const float expected[12] = {1, -1, 1, -1, 0, 0, 1, -1, 0, 0.75f, 1, -0.1f};
    for (std::size_t i = 0; i < 12; i++) CHECK(x[i] == expected[i]);
    CHECK(stage.clipped() - start == 7);  // +-1 itself is not limited; NaN counts

    // The volume comes first: nothing to limit at half of 1.56 (F-11).
    stage.configure(48000);
    stage.set_gain(0.5f);
    float loud[4] = {1.56f, -1.56f, 1.56f, -1.56f};
    stage.process(loud, 2);
    for (const float y : loud) CHECK(std::fabs(std::fabs(y) - 0.78f) < 1e-6f);
    CHECK(stage.clipped() - start == 7);

    // Any value, also with a gain of 0 and during a ramp.
    for (const float gain : {0.0f, 1.0f, 0.3f}) {
        stage.set_gain(gain);
        float any[8] = {kInfinity, -kInfinity, kNan, 3e38f, -3e38f, 1e-45f, 2, -2};
        stage.process(any, 4);
        for (const float y : any) CHECK(std::isfinite(y) && std::fabs(y) <= 1);
    }
}

// Plays a constant 0.5 in blocks and returns the gain of each frame. As in the render callback, the
// gain is set before every block, which must not start the ramp again.
std::vector<double> gains(OutputStage &stage, float gain, std::uint32_t frames,
                          std::uint32_t block) {
    std::vector<double> result;
    std::vector<float> data;
    while (result.size() < frames) {
        const std::uint32_t n = std::min(block, frames - static_cast<std::uint32_t>(result.size()));
        data.assign(std::size_t{n} * 2, 0.5f);
        stage.set_gain(gain);
        stage.process(data.data(), n);
        for (std::size_t f = 0; f < n; f++) {
            CHECK(data[2 * f] == data[2 * f + 1]);
            result.push_back(2 * static_cast<double>(data[2 * f]));
        }
    }
    return result;
}

// "A linear ramp" of 10 ms from a to b: no step, never back, and then exactly there.
void check_ramp(const std::vector<double> &g, double a, double b, double rate) {
    const double frames = kGainRampSeconds * rate;
    const double slope = (b - a) / frames;
    double previous = a;
    std::size_t reached = g.size();
    for (std::size_t i = 0; i < g.size(); i++) {
        CHECK((g[i] - previous) * (b - a) >= -1e-6);
        CHECK(std::fabs(g[i] - previous) <= std::fabs(slope) * 1.1 + 1e-6);
        const double line = std::fabs(slope) * static_cast<double>(i) < std::fabs(b - a)
                                ? a + slope * static_cast<double>(i)
                                : b;
        CHECK(std::fabs(g[i] - line) <= std::fabs(slope) * 2 + 1e-4);
        if (std::fabs(g[i] - b) < 1e-6) reached = std::min(reached, i);
        previous = g[i];
    }
    CHECK(std::fabs(static_cast<double>(reached) - frames) <= 3);
    CHECK(std::fabs(g.back() - b) < 1e-7);
}

void test_gain_ramp() {
    for (const std::uint32_t rate : {8000u, 44100u, 48000u, 192000u}) {
        for (const std::uint32_t block : {1u, 32u, 100u, 4096u}) {
            OutputStage stage;
            stage.configure(rate);
            const std::uint32_t frames = rate / 50;
            // The first gain applies at once.
            for (const double g : gains(stage, 1, 100, block)) CHECK(g == 1);
            check_ramp(gains(stage, 0.25f, frames, block), 1, 0.25, rate);
            check_ramp(gains(stage, 0, frames, block), 0.25, 0, rate);
            for (const double g : gains(stage, 0, 100, block)) CHECK(g == 0);
            check_ramp(gains(stage, 1, frames, block), 0, 1, rate);

            // "A change starts a ramp from the current gain", also in the middle of one.
            const std::vector<double> half = gains(stage, 0, rate / 200, block);
            CHECK(half.back() > 0.4 && half.back() < 0.6);
            check_ramp(gains(stage, 1, frames, block), half.back(), 1, rate);

            stage.configure(rate);
            for (const double g : gains(stage, 0.5f, 10, block)) CHECK(g == 0.5);
        }
    }
}

}  // namespace

int main() {
    test_estimator();
    test_estimator_break();
    test_estimator_dense();
    test_controller_open_loop();
    test_controller_smoothing();
    test_controller_closed_loop();
    test_offset_sources();
    test_unusable_offsets();
    test_request_limit();
    test_saving();
    test_idle_and_restart();
    test_new_target_keeps_the_offset();
    test_offset_of_an_earlier_device();
    test_latency_mean_and_placement();
    test_downmix();
    test_delayed_downmix();
    test_limiter();
    test_gain_ramp();
    return 0;
}
