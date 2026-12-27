// SPDX-License-Identifier: BSL-1.0
//
// The library against a simulated driver and output device: starts, breaks, drift.
#include "simulation.h"

namespace {

using sim::Options;
using sim::Simulation;

constexpr double kMillisecond = 0.001;

void check_clean(const vspk::RenderReport &r) {
    CHECK(r.late_frames == 0);
    CHECK(r.lost_frames == 0);
    CHECK(r.skipped_frames == 0);
    CHECK(r.missed_frames == 0);
    CHECK(r.clipped_samples == 0);
}

// Output running: every start is on target and complete.
void test_starts(double ppm) {
    for (const std::uint32_t rate : {44100u, 48000u, 192000u}) {
        for (const std::uint32_t buffer : {32u, 128u, 512u, 2048u, 4096u}) {
            Options options;
            options.rate = rate;
            options.output_buffer = buffer;
            // The client's cycles must fit into the margin.
            options.client_buffer = 128;
            options.wake_jitter = 0.0005;
            // Known, and not a whole number of ticks per callback: nothing may add up.
            options.output_ppm = ppm;
            sim::MemoryStore store;
            store.offsets[{"device", rate}] = ppm;
            Simulation s(options, &store);
            s.run(ppm == 0 ? 0 : 20);
            for (int i = 0; i < 20; i++) {
                s.run(0.05 + 0.0137 * i);
                s.clear();
                s.start_sound();
                s.run(0.3);
                s.stop_sound();
                s.run(0.2);
                CHECK(s.heard().first == s.first_written());
                CHECK(s.heard().jumps == 0);
                CHECK(s.heard().min_latency >= s.target() - 2.0);
                CHECK(s.heard().max_latency <= s.target() + 2.0);
                CHECK(s.report().spare_frames >= 0);
                CHECK(s.report().placement == static_cast<std::uint64_t>(i) + 1);
            }
            check_clean(s.report());
        }
    }
}

// A running output's time stamps are smoothed, so their jitter does not decide where a sound is
// placed (F-71).
void test_starts_with_jitter() {
    sim::MemoryStore store;
    store.offsets[{"device", 48000}] = 38;
    Options options;
    options.output_ppm = 38;
    options.jitter = 30;
    Simulation s(options, &store);
    s.run(5);
    double worst = 0;
    for (int i = 0; i < 200; i++) {
        s.run(0.51);
        s.clear();
        s.start_sound();
        s.run(0.1);
        s.stop_sound();
        worst = std::max(worst, s.worst() * 48000);
    }
    printf("200 starts with a jitter of +-30 frames: at most %.1f frames off\n", worst);
    CHECK(worst < 8);
}

// A USB output's time stamps wander slowly (F-73), too slowly for a mean over a second.
// With nothing saved, the output's rate is known after 30 s.
void test_starts_with_wander(bool saved) {
    sim::MemoryStore store;
    if (saved) store.offsets[{"device", 44100}] = 36;
    Options options;
    options.rate = 44100;
    options.output_ppm = 36;
    options.wander = 14;
    Simulation s(options, &store);
    s.run(saved ? 10 : 45);
    double worst = 0;
    for (int i = 0; i < 100; i++) {
        s.run(0.77);
        s.clear();
        s.start_sound();
        s.run(0.1);
        s.stop_sound();
        worst = std::max(worst, s.worst() * 44100);
    }
    printf("100 starts with a wander of +-14 frames: at most %.1f frames off\n", worst);
    CHECK(worst < 3);
}

// The output starts after the sound: the beginning is lost, the latency is the same.
void test_late_output() {
    Simulation s({});
    s.stop_output();
    s.run(1);
    s.start_sound();
    s.run(0.1);
    s.start_output(48000, 512);
    s.run(1);
    CHECK(s.heard().jumps == 0);
    CHECK(s.heard().first > s.first_written());
    CHECK(s.worst() * 48000 <= 2);
    const vspk::RenderReport r = s.report();
    CHECK(r.skipped_frames == static_cast<std::uint64_t>(s.heard().first));
    CHECK(r.spare_frames == -s.heard().first);
    CHECK(r.late_frames == 0 && r.lost_frames == 0 && r.missed_frames == 0);
}

void test_stalls() {
    for (const double seconds : {0.02, 0.2, 3.0}) {
        for (const bool jumps : {false, true}) {
            Options options;
            options.jitter = 30;
            Simulation s(options);
            s.start_sound();
            s.run(5);
            const std::uint64_t placement = s.report().placement;
            const std::int64_t before = s.heard().last;
            s.stall(seconds, jumps);
            s.run(seconds + 0.1);  // three callbacks to be sure, then it is placed again
            CHECK(s.report().placement == placement + (jumps ? 0 : 1));
            CHECK(s.report().missed_frames > 0);
            CHECK(static_cast<double>(s.report().missed_frames) <= seconds * 48000 + 60);
            CHECK(s.report().skipped_frames == 0);
            CHECK(s.heard().last > before);
            s.clear();
            s.run(5);
            CHECK(s.heard().jumps == 0);
            CHECK(s.worst() < kMillisecond);
        }
    }
    // One wrong time stamp changes nothing.
    Simulation s({});
    s.start_sound();
    s.run(5);
    s.wild_time_stamp(0.1);
    s.run(5);
    CHECK(s.report().placement == 1);
    CHECK(s.heard().jumps == 0);
    CHECK(s.worst() * 48000 <= 2);
    check_clean(s.report());
}

// A step too small for a break, but larger than the whole target.
void test_small_target() {
    for (const double step : {0.003, -0.003}) {
        Options options;
        options.rate = 192000;
        options.output_buffer = 32;
        options.client_buffer = 128;
        options.wake_jitter = 0.0005;
        Simulation s(options);
        s.start_sound();
        s.run(2);
        s.stall(step, false);
        s.run(0.1);
        s.clear();
        s.run(5);
        CHECK(s.heard().jumps == 0);
        CHECK(s.heard().frames > 900000);
        CHECK(s.worst() < kMillisecond);
    }
}

// The output is rebuilt, or stands still, in the middle of a sound.
void test_rebuilt_output() {
    Options options;
    options.output_ppm = 38;
    Simulation s(options);
    s.start_sound();
    s.run(20);
    CHECK(s.clock().correction_ppm > 1);
    s.stop_output();
    s.run(2.5);
    CHECK(s.clock().correction_ppm == 0);  // whatever the last report says
    s.start_output(48000, 256);
    s.run(1.1);
    const vspk::RenderReport r = s.report();
    CHECK(r.skipped_frames == 0);
    CHECK(r.missed_frames > 115000 && r.missed_frames < 125000);
    CHECK(std::fabs(s.clock().correction_ppm) < 2);  // not the old latency against the new target
}

// The output changes first; the virtual device follows a little later (SPEC 5.4).
void test_rate_changes() {
    sim::MemoryStore store;
    store.offsets[{"device", 44100}] = 38;
    store.offsets[{"device", 96000}] = 38;
    Options options;
    options.output_ppm = 38;
    options.client_buffer = 256;
    Simulation s(options, &store);
    s.set_virtual_rate(48000);
    s.start_sound();
    s.run(3);
    for (const std::uint32_t rate : {44100u, 96000u, 48000u}) {
        s.stop_output();
        s.run(0.3);
        s.start_output(rate, 512);
        s.clear();
        const vspk::RenderReport before = s.report();
        s.run(0.2);
        CHECK(s.heard().frames == 0);  // rates differ
        s.stop_sound();
        s.set_virtual_rate(rate);
        s.run(0.05);
        s.start_sound();
        s.run(5);
        CHECK(s.heard().first == s.first_written());
        CHECK(s.heard().jumps == 0);
        CHECK(s.worst() < kMillisecond);
        const vspk::RenderReport after = s.report();
        CHECK(after.late_frames == before.late_frames);
        CHECK(after.lost_frames == before.lost_frames);
        CHECK(after.skipped_frames == before.skipped_frames);
        CHECK(after.missed_frames == before.missed_frames);
    }
}

// Uniform jitter of +-12 frames gives the fit over 60 s the +-1 ppm of noise that F-14 measured.
constexpr double kUsbJitter = 12;

struct Drift {
    double ppm;
    double saved;   // NaN = nothing saved
    double jitter;  // frames at 48 kHz
    std::uint32_t rate;
    std::uint32_t buffer;
    double seconds;
};

void test_drift(const Drift &d) {
    sim::MemoryStore store;
    if (d.saved == d.saved) store.offsets[{"device", d.rate}] = d.saved;
    Options options;
    options.rate = d.rate;
    options.output_buffer = d.buffer;
    options.output_ppm = d.ppm;
    options.jitter = d.jitter * d.rate / 48000;
    options.client_buffer = 128;
    options.wake_jitter = 0.001;
    Simulation s(options, &store);
    // With nothing saved, the output has to run for a while before the offset is known.
    s.run(d.saved == d.saved ? 1.5 : 35);
    s.start_sound();
    double worst = 0;
    for (double t = 0; t < d.seconds; t += 10) {
        s.clear();
        s.run(10);
        CHECK(s.heard().jumps == 0);
        worst = std::max(worst, s.worst());
    }
    printf("drift %+.0f ppm, saved %+.0f, %u Hz, %u frames, %.0f s: worst %.3f ms, "
           "estimate %+.2f ppm\n",
           d.ppm, d.saved, d.rate, d.buffer, d.seconds, worst * 1000, s.clock().offset_ppm);
    CHECK(worst < kMillisecond);
    // Four standard deviations of the fit's slope: sigma / (sqrt(points) * window / sqrt(12)).
    const double noise =
        d.jitter / 48000 / std::sqrt(3.0) / (std::sqrt(60.0) * 60 / std::sqrt(12.0));
    CHECK(std::fabs(s.clock().offset_ppm - d.ppm) < 4 * noise * 1e6 + 0.1);
    CHECK(s.clock().source == vspk::OffsetSource::kMeasured);
    CHECK(std::fabs(s.applied_ppm() - d.ppm) < 15);
    CHECK(store.saves > 0);
    CHECK(s.report().placement == 1);
    check_clean(s.report());
}

// The first sound ever on a device, right after its output started: until the offset is known, only
// the correction works against the drift (F-15, F-70).
void test_unknown_offset() {
    Options options;
    options.output_ppm = 38;
    options.jitter = kUsbJitter;
    Simulation s(options);
    s.start_sound();
    s.run(90);
    printf("drift +38 ppm, not known yet: worst %.3f ms\n", s.worst() * 1000);
    CHECK(s.worst() < 1.2 * kMillisecond);
    s.clear();
    s.run(300);
    CHECK(s.worst() < kMillisecond);
    CHECK(s.heard().jumps == 0);
}

// Without the control the same setup drifts away, so the tests above can fail.
void test_open_loop() {
    Options options;
    options.output_ppm = 40;
    options.control = false;
    Simulation s(options);
    s.start_sound();
    s.run(120);
    CHECK(s.worst() > 4 * kMillisecond);
}

}  // namespace

int main() {
    test_starts(0);
    test_starts(38);
    test_starts(-20);
    test_starts_with_jitter();
    test_starts_with_wander(true);
    test_starts_with_wander(false);
    test_late_output();
    test_stalls();
    test_small_target();
    test_rebuilt_output();
    test_rate_changes();
    test_open_loop();
    test_unknown_offset();
    const double none = NAN;
    test_drift({38, none, kUsbJitter, 48000, 512, 1800});
    test_drift({-38, none, kUsbJitter, 48000, 512, 300});
    test_drift({38, 38, 30, 48000, 512, 600});
    test_drift({200, 199, kUsbJitter, 48000, 512, 300});
    test_drift({38, 30, kUsbJitter, 44100, 32, 120});
    test_drift({38, 38, kUsbJitter, 48000, 4096, 120});
    test_drift({-38, -38, kUsbJitter, 192000, 1024, 60});
    return 0;
}
