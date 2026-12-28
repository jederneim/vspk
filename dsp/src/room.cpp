// SPDX-License-Identifier: BSL-1.0
#include "room.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>
#include <random>

namespace vspk {
namespace {

constexpr double kPi = std::numbers::pi;
constexpr double kSpeedOfSound = 343;

double from_db(double db) { return std::pow(10, db / 20); }

// 0 before 0, 1 after 1.
double ramp(double x) { return 0.5 - 0.5 * std::cos(kPi * std::clamp(x, 0.0, 1.0)); }

std::size_t room_samples(const RenderSettings &settings, double rate) {
    return static_cast<std::size_t>(settings.room_length_ms / 1000 * rate);
}

void add(Signal &to, const Signal &x, std::size_t offset, double gain) {
    for (std::size_t i = 0; i < x.size() && offset + i < to.size(); i++) to[offset + i] += gain * x[i];
}

// The last fifth fades out.
void fade_end(EarSignals &h) {
    for (Signal &ear : h) {
        const std::size_t fade = ear.size() / 5;
        for (std::size_t i = 0; i < fade; i++)
            ear[ear.size() - 1 - i] *= ramp((static_cast<double>(i) + 0.5) / static_cast<double>(fade));
    }
}

void add_reflections(const Head &head, const RenderSettings &settings, const Direction &speaker,
                     std::size_t direct, EarSignals &out) {
    const double size[3] = {settings.box_length, settings.box_width, settings.box_height};
    // From the front right corner on the floor; x to the back, y to the left.
    const double ear[3] = {settings.box_listener * size[0], size[1] / 2,
                           std::min(settings.box_ear_height, 0.9 * size[2])};
    const double azimuth = static_cast<double>(speaker.azimuth) * kPi / 180,
                 elevation = static_cast<double>(speaker.elevation) * kPi / 180;
    const double toward[3] = {-std::cos(elevation) * std::cos(azimuth),
                              std::cos(elevation) * std::sin(azimuth), std::sin(elevation)};
    // The speaker stays inside.
    double distance = settings.box_distance;
    for (int i = 0; i < 3; i++) {
        if (toward[i] > 1e-6) distance = std::min(distance, 0.95 * (size[i] - ear[i]) / toward[i]);
        if (toward[i] < -1e-6) distance = std::min(distance, 0.95 * ear[i] / -toward[i]);
    }
    double source[3];
    for (int i = 0; i < 3; i++) source[i] = ear[i] + distance * toward[i];

    const int order = static_cast<int>(std::lround(settings.early_order));
    const double rate = head.rate();
    const double pole = std::exp(-2 * kPi * settings.wall_damping_hz / rate);
    // Images of the speaker behind each pair of walls: n reflections, to one side or the other.
    const auto image = [&](int axis, int n) {
        const double wall = size[axis] * n;
        return n % 2 == 0 ? wall + source[axis] : wall + size[axis] - source[axis];
    };
    for (int nx = -order; nx <= order; nx++) {
        for (int ny = -order; ny <= order; ny++) {
            for (int nz = -order; nz <= order; nz++) {
                const int count = std::abs(nx) + std::abs(ny) + std::abs(nz);
                if (count == 0 || count > order) continue;
                const double x = image(0, nx) - ear[0], y = image(1, ny) - ear[1],
                             z = image(2, nz) - ear[2];
                const double path = std::sqrt(x * x + y * y + z * z);
                double turn = std::atan2(y, -x) * 180 / kPi;
                if (turn < 0) turn += 360;
                const Direction from = {static_cast<float>(turn),
                                        static_cast<float>(std::asin(z / path) * 180 / kPi)};
                EarSignals h = head.measured(head.nearest(from));
                const std::size_t first = onset(h);
                const double delay = static_cast<double>(direct) - static_cast<double>(first) +
                                     (path - distance) / kSpeedOfSound * rate;
                if (delay < 0) continue;  // cannot be, with more than a few cm between the paths
                const double whole = std::floor(delay);
                const double gain = from_db(settings.early_db) * distance / path *
                                    std::pow(settings.wall_reflection, count);
                for (std::size_t e = 0; e < kEars; e++) {
                    Signal moved = sample_at(h[e], whole - delay, 1, h[e].size() + 1);
                    for (int i = 0; i < count; i++) {
                        double state = 0;
                        for (double &v : moved) v = state = (1 - pole) * v + pole * state;
                    }
                    add(out[e], moved, static_cast<std::size_t>(whole), gain);
                }
            }
        }
    }
}

void add_late(const Head &head, const RenderSettings &settings, std::uint32_t seed,
              std::size_t direct, EarSignals &out) {
    const double rate = head.rate();
    const std::size_t length = out[0].size();
    if (length <= direct) return;
    const std::size_t count = length - direct, size = std::bit_ceil(2 * count);

    // The energy of the reverberation relative to the direct sound, from the volume and the
    // absorption that belongs to the reverberation time (Sabine).
    const double volume = settings.box_length * settings.box_width * settings.box_height;
    const double surface = 2 * (settings.box_length * settings.box_width +
                                settings.box_length * settings.box_height +
                                settings.box_width * settings.box_height);
    const auto decay_time = [&](double f) {
        const double x = std::clamp(std::log2(f / 250) / 5, 0.0, 1.0);
        return settings.decay_low_s * std::pow(settings.decay_high_s / settings.decay_low_s, x);
    };
    const double absorption =
        std::min(0.161 * volume / decay_time(1000), 0.95 * surface);
    const double room_constant = absorption / (1 - absorption / surface);
    const double energy = 16 * kPi * settings.box_distance * settings.box_distance / room_constant;

    // Two independent noises, mixed in each frequency to the correlation that the ears have.
    // Everything up to the decay happens on spectra; the generator is the same on every machine.
    std::mt19937 generator(seed);
    std::array<Spectrum, 2> noise;
    for (Spectrum &n : noise) {
        Signal x(count);
        for (double &v : x) {
            const double u = (generator() + 1.0) / 4294967297.0, w = generator() / 4294967296.0;
            v = std::sqrt(-2 * std::log(u)) * std::cos(2 * kPi * w);
        }
        n = transform(x, size);
    }
    const std::vector<double> &power = head.diffuse_power(), &correlation = head.ear_correlation();
    // In octaves, each with its own decay. The bands overlap and add up to 1.
    constexpr double kLowest = 62.5;
    const int bands = static_cast<int>(std::ceil(std::log2(rate / 2 / kLowest))) + 1;
    for (int band = 0; band < bands; band++) {
        const double centre = kLowest * std::exp2(band);
        std::array<Spectrum, kEars> ears = {Spectrum(size), Spectrum(size)};
        bool any = false;
        for (std::size_t i = 1; i < size / 2; i++) {
            const double f = static_cast<double>(i) * rate / static_cast<double>(size);
            double x = std::log2(f / centre);
            if ((band == 0 && x < 0) || (band == bands - 1 && x > 0)) x = 0;
            if (std::fabs(x) >= 1) continue;
            const double weight = std::pow(std::cos(kPi / 2 * x), 2);
            const auto at = static_cast<std::size_t>(static_cast<double>(i) /
                                                     static_cast<double>(size) *
                                                     static_cast<double>(power.size()));
            const double level = weight * std::sqrt(power[at]);
            const double c = settings.late_ear_correlation * correlation[at];
            const double same = level * std::sqrt((1 + c) / 2), other = level * std::sqrt((1 - c) / 2);
            const auto a = same * noise[0][i], b = other * noise[1][i];
            ears[0][i] = a + b;
            ears[1][i] = a - b;
            ears[0][size - i] = std::conj(ears[0][i]);
            ears[1][size - i] = std::conj(ears[1][i]);
            any = true;
        }
        if (!any) continue;
        // 60 dB within the decay time. The sum of its squares is `energy`.
        const double loss = 3 * std::numbers::ln10 / (decay_time(centre) * rate);
        const double start = std::sqrt(energy * (1 - std::exp(-2 * loss)));
        const double middle = settings.late_start_ms / 1000 * rate;
        for (std::size_t e = 0; e < kEars; e++) {
            const Signal x = inverse_transform(std::move(ears[e]));
            for (std::size_t i = 0; i < count; i++) {
                const double t = static_cast<double>(i);
                out[e][direct + i] += from_db(settings.late_db) * start * std::exp(-loss * t) *
                                      ramp(t / (2 * middle)) * x[i];
            }
        }
    }
}

}  // namespace

EarSignals synthetic_room(const Head &head, const RenderSettings &settings, const Direction &speaker,
                          std::uint32_t seed, std::size_t direct) {
    EarSignals h;
    for (Signal &ear : h) ear.resize(direct + room_samples(settings, head.rate()));
    add_reflections(head, settings, speaker, direct, h);
    add_late(head, settings, seed, direct, h);
    fade_end(h);
    return h;
}

EarSignals measured_room(const Head &head, const Hrtf &room, const RenderSettings &settings,
                         const Direction &speaker, std::size_t direct) {
    std::size_t closest = 0;
    for (std::size_t i = 1; i < room.directions.size(); i++)
        if (angle_between(speaker, room.directions[i]) <
            angle_between(speaker, room.directions[closest]))
            closest = i;
    const double rate = head.rate(), step = room.rate / rate;
    EarSignals h;
    for (std::size_t e = 0; e < kEars; e++) {
        const float *from = room.response(closest, e);
        const Signal x(from, from + room.taps);
        h[e] = step == 1 ? x
                         : sample_at(x, 0, step,
                                     static_cast<std::size_t>(static_cast<double>(x.size()) / step));
        if (step != 1)
            for (double &v : h[e]) v *= step;
        h[e] = convolve(h[e], head.equalizer());
    }

    // As loud as the free-field responses: compare the direct sound of both.
    const std::size_t first = onset(h);
    const auto start = static_cast<std::size_t>(settings.measured_start_ms / 1000 * rate);
    const double fade = settings.measured_fade_ms / 1000 * rate;
    const EarSignals reference = head.toward(room.directions[closest]);
    double wanted = 0, found = 0;
    for (std::size_t e = 0; e < kEars; e++) {
        Signal before = h[e];
        before.resize(std::min(before.size(), first + start));
        found += weighted_power(before, rate);
        wanted += weighted_power(reference[e], rate);
    }
    const double gain = found > 0 ? from_db(settings.measured_db) * std::sqrt(wanted / found) : 0;

    EarSignals result;
    for (std::size_t e = 0; e < kEars; e++) {
        result[e].resize(direct + room_samples(settings, rate));
        for (std::size_t i = start; first + i < h[e].size() && direct + i < result[e].size(); i++)
            result[e][direct + i] =
                gain * ramp((static_cast<double>(i - start) + 0.5) / fade) * h[e][first + i];
    }
    fade_end(result);
    return result;
}

}  // namespace vspk
