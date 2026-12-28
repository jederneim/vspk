// SPDX-License-Identifier: BSL-1.0
//
// The IR builder with heads whose right answers are known, with nonsense, and with the HRTFs in
// dsp/data.
//
//   ir_builder_test DATA_DIRECTORY

#include "ir_builder.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <numbers>
#include <random>
#include <string>
#include <vector>

#include "check.h"
#include "head.h"
#include "room.h"

namespace {

using vspk::BuildInfo;
using vspk::EarSignals;
using vspk::Hrtf;
using vspk::ImpulseResponses;
using vspk::RenderSettings;
using vspk::RoomKind;
using vspk::Signal;

constexpr double kPi = std::numbers::pi;
std::string data;

#define CHECK_NEAR(a, b, error)                                                            \
    do {                                                                                   \
        const double value_ = (a), wanted_ = (b);                                          \
        if (!(std::fabs(value_ - wanted_) <= (error))) {                                   \
            std::fprintf(stderr, "%s:%d: %s is %g, not %g\n", __FILE__, __LINE__, #a, value_, \
                         wanted_);                                                         \
            std::exit(1);                                                                  \
        }                                                                                  \
    } while (0)

double db(double power) { return 10 * std::log10(power + 1e-30); }

RenderSettings plain() {
    RenderSettings s;
    s.room = RoomKind::kNone;
    return s;
}

// Two ears 18 cm apart without a head between them: sound comes later to the far ear, by up to
// 0.52 ms, and a little softer.
constexpr double kLateness = 0.09 / 343;
Hrtf simple_head(std::uint32_t rate, int step, const Signal &color = {1}) {
    Hrtf hrtf;
    hrtf.rate = rate;
    hrtf.taps = rate / 100;
    for (int e = -75; e <= 75; e += 15)
        for (int a = 0; a < 360; a += step)
            hrtf.directions.push_back({static_cast<float>(a), static_cast<float>(e)});
    for (const vspk::Direction &d : hrtf.directions) {
        const double side = std::sin(static_cast<double>(d.azimuth) * kPi / 180) *
                            std::cos(static_cast<double>(d.elevation) * kPi / 180);
        for (const double sign : {-1., 1.}) {
            Signal impulse(1);
            impulse[0] = 1 - 0.3 * sign * side;
            const double at = (0.0015 + kLateness * sign * side) * rate;
            const Signal h = vspk::convolve(vspk::sample_at(impulse, -at, 1, hrtf.taps), color);
            for (std::size_t i = 0; i < hrtf.taps; i++)
                hrtf.samples.push_back(static_cast<float>(h[i]));
        }
    }
    CHECK(vspk::hrtf_problem(hrtf).empty());
    return hrtf;
}

ImpulseResponses build(const Hrtf &hrtf, const RenderSettings &settings, double rate,
                       const Hrtf *room = nullptr, BuildInfo *info = nullptr) {
    std::string error;
    auto result = vspk::build_impulse_responses(hrtf, room, settings, rate, &error, info);
    if (!result) std::fprintf(stderr, "%s\n", error.c_str());
    CHECK(result);
    return *result;
}

Signal signal(const std::vector<float> &h) { return Signal(h.begin(), h.end()); }

double power_at(const Signal &h, double f, double rate) {
    std::complex<double> sum = 0;
    for (std::size_t i = 0; i < h.size(); i++)
        sum += h[i] * std::polar(1.0, -2 * kPi * f / rate * static_cast<double>(i));
    return std::norm(sum);
}

// By how many seconds b is later than a, from the phase at 500 Hz.
double lateness(const Signal &a, const Signal &b, double rate) {
    std::complex<double> x = 0, y = 0;
    for (std::size_t i = 0; i < a.size(); i++)
        x += a[i] * std::polar(1.0, -2 * kPi * 500 / rate * static_cast<double>(i));
    for (std::size_t i = 0; i < b.size(); i++)
        y += b[i] * std::polar(1.0, -2 * kPi * 500 / rate * static_cast<double>(i));
    return -std::arg(y / x) / (2 * kPi * 500);
}

// Where the energy is, in seconds: good for single impulses.
double center(const Signal &h, double rate) {
    double sum = 0, moment = 0;
    for (std::size_t i = 0; i < h.size(); i++) {
        sum += h[i] * h[i];
        moment += h[i] * h[i] * static_cast<double>(i);
    }
    return moment / sum / rate;
}

void tools() {
    std::mt19937 generator(1);
    std::uniform_real_distribution<double> uniform(-1, 1);
    Signal x(300), y(77);
    for (double &v : x) v = uniform(generator);
    for (double &v : y) v = uniform(generator);
    const Signal back = vspk::inverse_transform(vspk::transform(x, 512));
    for (std::size_t i = 0; i < x.size(); i++) CHECK_NEAR(back[i], x[i], 1e-12);
    const Signal product = vspk::convolve(x, y);
    CHECK(product.size() == 376);
    double direct = 0;
    for (std::size_t i = 0; i < 77; i++) direct += y[i] * x[200 - i];
    CHECK_NEAR(product[200], direct, 1e-10);

    CHECK(vspk::sample_at(x, 0, 1, 300) == x);
    CHECK(vspk::sample_at(x, 5, 1, 10) == Signal(x.begin() + 5, x.begin() + 15));
    // A sine, between its samples and at other rates.
    Signal sine(4000);
    for (std::size_t i = 0; i < sine.size(); i++) sine[i] = std::sin(0.9 * static_cast<double>(i));
    for (const double step : {1., 0.25, 160. / 147, 147. / 160, 2.}) {
        const Signal at = vspk::sample_at(sine, 1000.3, step, 1000);
        for (std::size_t i = 0; i < at.size(); i++)
            CHECK_NEAR(at[i], std::sin(0.9 * (1000.3 + static_cast<double>(i) * step)), 1e-3);
    }
    // Nothing is folded back.
    for (std::size_t i = 0; i < sine.size(); i++) sine[i] = std::sin(2.0 * static_cast<double>(i));
    for (const double v : vspk::sample_at(sine, 1000, 2, 900)) CHECK_NEAR(v, 0, 1e-3);

    // A minimum-phase response keeps the magnitude and comes at once.
    std::vector<double> magnitude(4096);
    for (std::size_t i = 0; i <= 2048; i++) {
        const double value = 1 + 0.5 * std::sin(static_cast<double>(i) / 200);
        magnitude[i] = value;
        if (i > 0) magnitude[4096 - i] = value;
    }
    const Signal h = vspk::minimum_phase(magnitude, 1000);
    for (std::size_t i = 100; i < 2000; i += 100)
        CHECK_NEAR(std::sqrt(power_at(h, static_cast<double>(i), 4096)), magnitude[i], 0.01);
    CHECK(center(h, 1) < 10);

    // K-weighting as published for 48 kHz.
    const auto k = [](double f) { return db(f * vspk::loudness_weight(f)); };
    CHECK_NEAR(k(997), 0.69, 0.1);
    CHECK_NEAR(k(10000), 4.0, 0.1);
    CHECK_NEAR(k(100), -1.1, 0.2);
    CHECK_NEAR(vspk::weighted_power({0, 0.5}, 48000), 0.25, 1e-9);
}

void directions() {
    const Hrtf head = simple_head(48000, 5);
    const ImpulseResponses r = build(head, plain(), 48000);
    CHECK(r.rate == 48000 && r.latency_frames == 24);
    const auto energy = [&r](std::size_t c, std::size_t ear) {
        double sum = 0;
        for (const float x : r.h[c][ear]) sum += static_cast<double>(x) * static_cast<double>(x);
        return sum;
    };
    const RenderSettings s;
    const double angles[] = {s.front_angle, -s.front_angle, 0,           0,
                             s.side_angle,  -s.side_angle,  s.rear_angle, -s.rear_angle};
    for (std::size_t c = 0; c < VSPK_CHANNELS; c++) {
        if (c == 3) continue;
        const double side = std::sin(angles[c] * kPi / 180);
        CHECK_NEAR(lateness(signal(r.h[c][0]), signal(r.h[c][1]), 48000), 2 * kLateness * side, 2e-6);
        CHECK_NEAR(energy(c, 0) / energy(c, 1), std::pow((1 + 0.3 * side) / (1 - 0.3 * side), 2),
                   0.05 * energy(c, 0) / energy(c, 1));
    }
    // The nearest ear of all, that of a side speaker, hears it after the declared latency.
    double first = 1;
    for (std::size_t c = 0; c < VSPK_CHANNELS; c++)
        if (c != 3)
            first = std::min({first, center(signal(r.h[c][0]), 48000), center(signal(r.h[c][1]), 48000)});
    // (Its ringing counts as its beginning, so the middle comes a little later.)
    CHECK_NEAR(first * 48000, r.latency_frames + 2.5, 2.5);

    // As loud as the downmix.
    double power = 0;
    for (const std::size_t c : {0u, 1u})
        for (const auto &h : r.h[c]) power += vspk::weighted_power(signal(h), 48000) / 2;
    CHECK_NEAR(power, 0.25, 0.001);

    RenderSettings louder = plain();
    louder.gain = 0.25;
    louder.side_db = 6.0206;
    const ImpulseResponses changed = build(head, louder, 48000);
    CHECK_NEAR(vspk::weighted_power(signal(changed.h[0][0]), 48000) /
                   vspk::weighted_power(signal(r.h[0][0]), 48000), 0.25, 0.001);
    CHECK_NEAR(vspk::weighted_power(signal(changed.h[4][0]), 48000) /
                   vspk::weighted_power(signal(r.h[4][0]), 48000), 1, 0.001);
}

void interpolation() {
    // With 15 degrees between them, 22.5 has to be calculated.
    const Hrtf coarse = simple_head(48000, 15);
    const vspk::Head head(coarse, plain());
    const EarSignals h = head.toward({22.5f, 7.5f});
    const double side = std::sin(22.5 * kPi / 180) * std::cos(7.5 * kPi / 180);
    CHECK_NEAR(lateness(h[0], h[1], 48000), 2 * kLateness * side, 4e-6);
    // The high frequencies are not lost.
    const EarSignals exact = head.toward({15, 0});
    for (const double f : {1000., 8000., 16000.})
        CHECK_NEAR(db(power_at(h[0], f, 48000)), db(power_at(exact[0], f, 48000)), 1);
    CHECK_NEAR(vspk::angle_between({350, 0}, {10, 0}), 20, 1e-3);
    CHECK_NEAR(vspk::angle_between({0, 90}, {123, 80}), 10, 1e-3);
}

void rates() {
    for (const std::uint32_t from : {44100u, 48000u, 96000u}) {
        const Hrtf head = simple_head(from, 15);
        double reference = 0;
        for (const double rate :
             {48000., 8000., 16000., 44100., 88200., 96000., 176400., 192000.}) {
            const ImpulseResponses r = build(head, plain(), rate);
            CHECK(r.rate == rate);
            CHECK(r.latency_frames <= 0.001 * rate);
            const double level = db(power_at(signal(r.h[0][0]), 1000, rate));
            if (reference == 0) reference = level;
            CHECK_NEAR(level, reference, 0.3);
            if (rate >= 44100)
                CHECK_NEAR(db(power_at(signal(r.h[0][0]), 15000, rate)), level, 1);
            CHECK_NEAR(center(signal(r.h[4][0]), rate) * from, r.latency_frames / rate * from + 2.5, 3);
        }
    }
}

void equalization() {
    // A loudspeaker with a peak and less treble colors all directions alike: that has to go.
    Signal color = {0.6, 0.3, 0.1};
    const double w = 2 * kPi * 3000 / 48000;
    Signal ring(200);
    for (std::size_t i = 0; i < ring.size(); i++)
        ring[i] = 0.2 * std::pow(0.93, static_cast<double>(i)) * std::sin(w * static_cast<double>(i + 1));
    ring[0] += 1;
    color = vspk::convolve(color, ring);
    const Hrtf clean = simple_head(48000, 15), colored = simple_head(48000, 15, color);
    const auto spread = [&](const Hrtf &hrtf, double amount) {
        RenderSettings s = plain();
        s.eq_amount = amount;
        const Signal h = signal(build(hrtf, s, 48000).h[0][0]);
        const Signal wanted = signal(build(clean, plain(), 48000).h[0][0]);
        double least = 1e9, most = -1e9;
        for (double f = 100; f < 16000; f *= 1.1) {
            const double d = db(power_at(h, f, 48000)) - db(power_at(wanted, f, 48000));
            least = std::min(least, d);
            most = std::max(most, d);
        }
        return most - least;
    };
    CHECK(spread(colored, 0) > 10);
    CHECK(spread(colored, 1) < 2);
}

void bass() {
    const Hrtf head = simple_head(48000, 15);
    for (const double rate : {8000., 44100., 192000.}) {
        RenderSettings s = plain();
        s.lfe_db = -6.0206;
        const ImpulseResponses r = build(head, s, rate);
        CHECK(r.h[3][0] == r.h[3][1]);
        const Signal h = signal(r.h[3][0]);
        CHECK_NEAR(db(power_at(h, 20, rate)), db(0.0625), 0.1);
        CHECK_NEAR(db(power_at(h, 120, rate)), db(0.0625) - 6, 0.1);
        CHECK_NEAR(db(power_at(h, 480, rate)), db(0.0625) - 48, 1);
        for (std::size_t i = 0; i < r.latency_frames; i++) CHECK(h[i] == 0);
    }
}

double part_energy(const Signal &h, double from, double to) {
    double sum = 0;
    for (auto i = static_cast<std::size_t>(from); i < std::min(h.size(), static_cast<std::size_t>(to)); i++)
        sum += h[i] * h[i];
    return sum;
}

double correlation(const EarSignals &h, std::size_t from, std::size_t to) {
    double both = 0, left = 0, right = 0;
    for (std::size_t i = from; i < to; i++) {
        both += h[0][i] * h[1][i];
        left += h[0][i] * h[0][i];
        right += h[1][i] * h[1][i];
    }
    return both / std::sqrt(left * right);
}

void synthetic_room() {
    const Hrtf hrtf = simple_head(48000, 15);
    RenderSettings s;
    s.late_db = -100;
    s.room_length_ms = 100;
    const vspk::Head head(hrtf, s);

    // One wall after the other for a speaker in front: the floor, the ceiling, the sides, the back.
    s.early_order = 1;
    s.wall_damping_hz = 20000;
    s.box_height = 3;  // no two of them at the same time
    const vspk::Direction front = {0, 0};
    EarSignals h = vspk::synthetic_room(head, s, front, 1, 100);
    const auto path = [&](double across, double along) { return std::hypot(across, along); };
    const double d = s.box_distance, ear_x = s.box_listener * s.box_length;
    const std::vector<std::pair<double, double>> walls = {
        {path(2 * s.box_ear_height, d), 1},
        {path(2 * (s.box_height - s.box_ear_height), d), 1},
        {path(s.box_width, d), 2},
        {2 * ear_x - d, 1},
        {2 * (s.box_length - ear_x) + d, 1}};
    double seen = 0;
    for (const auto &[length, count] : walls) {
        const double at = 100 + (length - d) / 343 * 48000;
        const double e = part_energy(h[0], at - 20, at + 35);
        CHECK(e > 0);
        seen += e;
    }
    CHECK_NEAR(part_energy(h[0], 0, 1e9) / seen, 1, 0.1);
    CHECK_NEAR(part_energy(h[0], 0, 102), 0, 1e-9);
    // From the back wall, 1/distance and one reflection.
    const double at = 100 + (walls[4].first - d) / 343 * 48000;
    const EarSignals straight = head.toward({180, 0});
    CHECK_NEAR(part_energy(h[0], at - 20, at + 35) / part_energy(straight[0], 0, 1e9),
               std::pow(s.wall_reflection * d / walls[4].first, 2), 0.02);

    // Only noise: its decay, its level and its correlation between the ears.
    s = RenderSettings();
    s.early_order = 0;
    s.late_db = 0;
    s.late_start_ms = 1;
    s.decay_low_s = s.decay_high_s = 0.4;
    s.room_length_ms = 400;
    h = vspk::synthetic_room(head, s, front, 1, 0);
    for (const Signal &ear : h) {
        const double early = part_energy(ear, 1000, 5000), late = part_energy(ear, 10600, 14600);
        CHECK_NEAR(db(early / late), 60 * 0.2 / 0.4, 1.5);
        const double volume = 6 * 4.5 * 2.7, surface = 2 * (6 * 4.5 + 6 * 2.7 + 4.5 * 2.7);
        const double a = 0.161 * volume / 0.4, constant = a / (1 - a / surface);
        const double direct = part_energy(straight[0], 0, 1e9);
        CHECK_NEAR(db(part_energy(ear, 0, 1e9) / direct),
                   db(16 * kPi * s.box_distance * s.box_distance / constant), 1);
    }
    const auto filtered = [](const EarSignals &x, double low, double high) {
        EarSignals y;
        for (std::size_t e = 0; e < 2; e++) {
            vspk::Spectrum f = vspk::transform(x[e], 32768);
            for (std::size_t i = 0; i < f.size(); i++) {
                const double hz = static_cast<double>(std::min(i, f.size() - i)) * 48000 / 32768;
                if (hz < low || hz > high) f[i] = 0;
            }
            y[e] = vspk::inverse_transform(f);
        }
        return y;
    };
    CHECK(correlation(filtered(h, 50, 250), 500, 15000) > 0.8);
    CHECK(std::fabs(correlation(filtered(h, 2000, 16000), 500, 15000)) < 0.15);
    const EarSignals other = vspk::synthetic_room(head, s, front, 2, 0);
    CHECK(std::fabs(correlation({h[0], other[0]}, 500, 15000)) < 0.15);
}

void measured_room() {
    const Hrtf hrtf = simple_head(48000, 15);
    // The same head with a softer loudspeaker, an echo after 10 ms, and another rate.
    for (const std::uint32_t rate : {48000u, 44100u}) {
        Hrtf room = simple_head(rate, 45);
        const std::uint32_t taps = rate / 10;
        std::vector<float> samples(room.directions.size() * 2 * taps);
        for (std::size_t r = 0; r < room.directions.size() * 2; r++)
            for (std::uint32_t i = 0; i < room.taps; i++) {
                const float x = 0.25f * room.samples[r * room.taps + i];
                samples[r * taps + i] += x;
                samples[r * taps + i + rate / 100] += 0.5f * x;
            }
        room.kind = Hrtf::Kind::kRoom;
        room.taps = taps;
        room.samples = samples;
        RenderSettings s;
        const vspk::Head head(hrtf, s);
        const EarSignals h = vspk::measured_room(head, room, s, {0, 0}, 200);
        CHECK_NEAR(part_energy(h[0], 0, 200 + 144), 0, 1e-12);
        const EarSignals direct = head.toward({0, 0});
        CHECK_NEAR(vspk::weighted_power(h[0], 48000) / vspk::weighted_power(direct[0], 48000), 0.25,
                   0.01);
        const double at = center(h[0], 48000) * 48000 - 200;
        CHECK_NEAR(at, 480 + center(direct[0], 48000) * 48000 -
                           static_cast<double>(vspk::onset(direct)), 1.5);
    }
}

void amount() {
    const Hrtf head = simple_head(48000, 15);
    RenderSettings s;
    BuildInfo half, whole;
    s.room_amount = 0;
    const ImpulseResponses none = build(head, s, 48000), without = build(head, plain(), 48000);
    CHECK(none.h == without.h);
    s.room_amount = 0.5;
    const ImpulseResponses first = build(head, s, 48000, nullptr, &half);
    CHECK(build(head, s, 48000).h == first.h);
    s.room_amount = 1;
    const ImpulseResponses more = build(head, s, 48000, nullptr, &whole);
    for (std::size_t c = 0; c < VSPK_CHANNELS; c++)
        if (c != 3) CHECK_NEAR(whole.room_db[c] - half.room_db[c], 6.02, 0.01);
    CHECK(whole.seconds > 0.1 && whole.seconds <= 0.31);
    // The loudness stays.
    double power = 0;
    for (const std::size_t c : {0u, 1u})
        for (const auto &h : more.h[c]) power += vspk::weighted_power(signal(h), 48000) / 2;
    CHECK_NEAR(power, 0.25, 0.002);
    double sum = 0;
    for (std::size_t c = 0; c < VSPK_CHANNELS; c++)
        for (const float x : more.h[c][0]) sum += static_cast<double>(std::fabs(x));
    CHECK_NEAR(whole.worst_case[0], sum, 0.001);
}

void refused() {
    const Hrtf head = simple_head(48000, 45);
    std::string error;
    const auto works = [&](const RenderSettings &s, double rate, const Hrtf *room = nullptr) {
        error.clear();
        const bool result = vspk::build_impulse_responses(head, room, s, rate, &error).has_value();
        CHECK(result == error.empty());
        return result;
    };
    CHECK(works(plain(), 48000));
    for (const double rate : {0., 7999., 192001., 384000., -48000., std::nan("")})
        CHECK(!works(plain(), rate));
    RenderSettings s = plain();
    s.room = RoomKind::kMeasured;
    CHECK(!works(s, 48000));
    CHECK(!works(s, 48000, &head));
    for (const vspk::RenderParameter &p : vspk::render_parameters()) {
        for (const double value : {p.low - 1, p.high + 1, std::nan("")}) {
            s = plain();
            s.*p.value = value;
            CHECK(!works(s, 48000));
            CHECK(!vspk::set_render_parameter(&s, p.name, value, &error));
        }
        for (const double value : {p.low, p.high}) {
            s = RenderSettings();
            CHECK(vspk::set_render_parameter(&s, p.name, value, &error));
            CHECK(s.*p.value == value);
            const bool result = works(s, 16000);
            CHECK(result || value == 0);  // no gain is no result
        }
    }
    CHECK(!vspk::set_render_parameter(&s, "no_such", 1, &error));
}

// Valid files with nonsense in them: any answer but a crash or numbers that are none.
void nonsense() {
    std::mt19937 generator(1);
    std::uniform_real_distribution<float> uniform(-1, 1);
    int built = 0;
    for (int i = 0; i < 60; i++) {
        const auto random = [&](Hrtf::Kind kind) {
            Hrtf h;
            h.kind = kind;
            constexpr std::uint32_t kRates[] = {8000, 11025, 44100, 48000, 383999};
            constexpr std::uint32_t kTaps[] = {16, 17, 100, 3000};
            h.rate = kRates[generator() % 5];
            h.taps = kTaps[generator() % 4];
            h.directions.resize(1 + generator() % 9);
            for (auto &d : h.directions)
                d = generator() % 3 ? vspk::Direction{180 + 179 * uniform(generator), 90 * uniform(generator)}
                                    : vspk::Direction{0, 0};
            h.samples.resize(h.directions.size() * 2 * h.taps);
            const float level = generator() % 3 == 0 ? 1e6f : 1e-3f;
            for (float &x : h.samples)
                x = generator() % 4 ? 0 : level * uniform(generator);
            h.samples[generator() % h.samples.size()] = level;
            CHECK(vspk::hrtf_problem(h).empty());
            return h;
        };
        const Hrtf hrtf = random(Hrtf::Kind::kFreeField), room = random(Hrtf::Kind::kRoom);
        RenderSettings s;
        s.room = static_cast<RoomKind>(generator() % 3);
        s.room_length_ms = 50;
        std::string error;
        const auto r = vspk::build_impulse_responses(hrtf, &room, s, generator() % 2 ? 48000 : 8000,
                                                     &error);
        if (!r) continue;
        built++;
        for (const auto &channel : r->h)
            for (const auto &h : channel)
                for (const float x : h) CHECK(std::isfinite(x));
    }
    CHECK(built > 20);
}

void shipped() {
    for (const char *name : {"KU100", "KEMAR"}) {
        std::string error;
        const auto hrtf = vspk::read_hrtf_file(data + "/" + name + ".vhrtf", &error);
        const auto room = vspk::read_hrtf_file(data + "/" + name + "-room.vhrtf", &error);
        CHECK(hrtf && room && room->kind == Hrtf::Kind::kRoom);
        CHECK(hrtf->directions.size() == 314 && room->directions.size() == 8);
        for (const RoomKind kind : {RoomKind::kNone, RoomKind::kSynthetic, RoomKind::kMeasured}) {
            RenderSettings s;
            s.room = kind;
            const ImpulseResponses r = build(*hrtf, s, 48000, &*room);
            const auto level = [&r](std::size_t c, std::size_t ear) {
                return db(vspk::weighted_power(signal(r.h[c][ear]), 48000));
            };
            // Left is left and about as loud as right is on the right; the middle is in the middle.
            for (const std::size_t c : {0u, 4u, 6u}) {
                CHECK(level(c, 0) > level(c, 1) + 3);
                CHECK_NEAR(level(c, 0), level(c + 1, 1), 1.5);
                CHECK_NEAR(level(c, 1), level(c + 1, 0), 2.5);
            }
            CHECK_NEAR(level(2, 0), level(2, 1), 1.5);
            // Bass from everywhere reaches both ears alike. A room cancels single frequencies, not at
            // both ears equally, so the mean over the band counts there.
            const auto bass = [&r](std::size_t c, std::size_t ear) {
                double sum = 0;
                for (int f = 50; f <= 160; f += 5) sum += power_at(signal(r.h[c][ear]), f, 48000);
                return db(sum / 23);
            };
            for (std::size_t c = 0; c < 8; c++)
                if (c != 3) CHECK_NEAR(bass(c, 0), bass(c, 1), kind == RoomKind::kNone ? 1 : 2);
        }
    }
}

}  // namespace

int main(int argc, char **argv) {
    CHECK(argc == 2);
    data = argv[1];
    tools();
    directions();
    interpolation();
    rates();
    equalization();
    bass();
    synthetic_room();
    measured_room();
    amount();
    refused();
    nonsense();
    shipped();
    puts("ok");
    return 0;
}
