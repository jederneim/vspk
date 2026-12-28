// SPDX-License-Identifier: BSL-1.0
//
// Material for listening tests of the binaural rendering, and what puts the versions of it together
// (docs/TESTING.md). Not part of the product. dsp/tools/listening.sh makes the voices and calls it.
//
//   vspk-listening make VOICES OUT     8-channel files: music, film, circle
//   vspk-listening place CHANNEL IN.wav OUT.wav     a mono file into one of the 8 channels
//   vspk-listening join OUT.wav LUFS ITEM...        stereo files one after the other
//
// ITEM: say:FILE (an announcement, mono), as:FILE (all of these get the same gain, which gives the first
// the wanted loudness) or match:FILE (each gets the wanted loudness). No sample gets above -3 dB: else
// everything becomes quieter.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numbers>
#include <random>
#include <string>
#include <vector>

#include "wav.h"
#include "wav_reader.h"

namespace {

constexpr double kRate = 48000, kPi = std::numbers::pi;
constexpr std::size_t kChannels = 8;
enum Channel : std::size_t { kL, kR, kC, kLfe, kLs, kRs, kRls, kRrs };
using Mono = std::vector<double>;

std::size_t at(double seconds) { return static_cast<std::size_t>(seconds * kRate); }

[[noreturn]] void fail(const std::string &why) {
    std::fprintf(stderr, "vspk-listening: %s\n", why.c_str());
    std::exit(1);
}

WavFile load(const std::string &path, std::size_t channels) {
    std::string error;
    auto wav = read_wav(path, &error);
    if (!wav) fail(path + ": " + error);
    if (wav->channels != channels || wav->rate != static_cast<std::uint32_t>(kRate))
        fail(path + ": wrong format");
    return *wav;
}
Mono load_mono(const std::string &path) {
    const WavFile wav = load(path, 1);
    Mono x(wav.samples.begin(), wav.samples.end());
    // `say` leaves silence at both ends.
    const auto loud = [](double v) { return std::fabs(v) > 0.003; };
    const auto first = std::find_if(x.begin(), x.end(), loud);
    const auto last = std::find_if(x.rbegin(), x.rend(), loud).base();
    return first < last ? Mono(first, last) : Mono();
}
void save(const std::string &path, const std::vector<float> &samples, std::size_t channels) {
    WavWriter out;
    if (!out.open(path) ||
        !out.write(samples.data(), samples.size() / channels, static_cast<std::uint32_t>(channels),
                   static_cast<std::uint32_t>(kRate)) ||
        !out.close())
        fail(path + ": cannot write");
}

// ---- Material

struct Scene {
    explicit Scene(double seconds) {
        for (Mono &x : channels) x.assign(at(seconds), 0.0);
    }
    std::array<Mono, kChannels> channels;

    void add(std::size_t channel, double when, const Mono &x, double gain) {
        Mono &to = channels[channel];
        for (std::size_t i = 0; i < x.size() && at(when) + i < to.size(); i++)
            to[at(when) + i] += gain * x[i];
    }
    // Between two channels, with constant power. share: 0 the first, 1 the second.
    void pan(std::size_t a, std::size_t b, double share, double when, const Mono &x, double gain) {
        add(a, when, x, gain * std::cos(share * kPi / 2));
        add(b, when, x, gain * std::sin(share * kPi / 2));
    }
    void write(const std::string &path) const {
        double peak = 0;
        for (const Mono &x : channels)
            for (const double v : x) peak = std::max(peak, std::fabs(v));
        std::vector<float> all(channels[0].size() * kChannels);
        for (std::size_t c = 0; c < kChannels; c++)
            for (std::size_t i = 0; i < channels[c].size(); i++)
                all[i * kChannels + c] = static_cast<float>(channels[c][i] * 0.7 / peak);
        save(path, all, kChannels);
    }
};

Mono noise(double seconds, unsigned seed) {
    std::mt19937 generator(seed);
    Mono x(at(seconds));
    for (double &v : x) v = generator() / 2147483648.0 - 1;
    return x;
}
Mono low_pass(Mono x, double hz) {
    const double k = 1 - std::exp(-2 * kPi * hz / kRate);
    double y = 0;
    for (double &v : x) v = y += k * (v - y);
    return x;
}
Mono high_pass(const Mono &x, double hz) {
    Mono y = low_pass(x, hz);
    for (std::size_t i = 0; i < x.size(); i++) y[i] = x[i] - y[i];
    return y;
}
Mono fade(Mono x, double in, double out) {
    for (std::size_t i = 0; i < x.size(); i++) {
        const double t = static_cast<double>(i) / kRate, rest = static_cast<double>(x.size() - i) / kRate;
        x[i] *= std::min({1.0, t / in, rest / out});
    }
    return x;
}
// Partials with the given strength, decaying; higher ones faster.
Mono note(double hz, double seconds, double decay, const std::vector<double> &partials) {
    Mono x(at(seconds));
    for (std::size_t i = 0; i < x.size(); i++) {
        const double t = static_cast<double>(i) / kRate;
        for (std::size_t p = 0; p < partials.size(); p++) {
            const auto n = static_cast<double>(p + 1);
            x[i] += partials[p] * std::sin(2 * kPi * hz * n * t) * std::exp(-t / decay * std::sqrt(n));
        }
    }
    return fade(std::move(x), 0.004, 0.03);
}
Mono kick() {
    Mono x(at(0.35));
    for (std::size_t i = 0; i < x.size(); i++) {
        const double t = static_cast<double>(i) / kRate;
        x[i] = std::sin(2 * kPi * (48 * t + 5.5 * (1 - std::exp(-t * 28)))) * std::exp(-t * 11);
    }
    return fade(std::move(x), 0.001, 0.05);
}
Mono burst(double seconds, double decay, double low, double high, unsigned seed) {
    Mono x = high_pass(low_pass(noise(seconds, seed), high), low);
    for (std::size_t i = 0; i < x.size(); i++) x[i] *= std::exp(-static_cast<double>(i) / kRate / decay);
    return fade(std::move(x), 0.001, 0.02);
}

double pitch(int midi) { return 440 * std::pow(2, (midi - 69) / 12.0); }

// A small band in front; with surround also its hall and a pad around the listener.
Scene music(bool surround) {
    constexpr double kBeat = 60.0 / 92;
    Scene s(kBeat * 25);
    const int chords[4][4] = {{57, 60, 64, 67}, {53, 57, 60, 64}, {48, 55, 60, 64}, {55, 59, 62, 65}};
    const int bass[4] = {33, 29, 36, 31};
    const int melody[] = {76, 0, 74, 72, 0, 72, 74, 76, 79, 0, 76, 74, 0, 71, 72, 74};
    for (int bar = 0; bar < 6; bar++) {
        const double begin = bar * 4 * kBeat;
        const auto &chord = chords[bar % 4];
        for (int beat = 0; beat < 4; beat++) {
            const double t = begin + beat * kBeat;
            if (beat % 2 == 0) s.pan(kL, kR, 0.5, t, kick(), 0.9);
            else s.pan(kL, kR, 0.45, t, burst(0.25, 0.06, 300, 7000, 11), 0.9);
            for (int half = 0; half < 2; half++)
                s.pan(kL, kR, 0.75, t + half * kBeat / 2,
                      burst(0.08, half ? 0.03 : 0.015, 6000, 16000, 12), 0.35);
            s.pan(kL, kR, 0.5, t, note(pitch(bass[bar % 4]), kBeat * 0.9, 0.5, {1, 0.5, 0.25, 0.1}), 0.45);
        }
        for (int half = 0; half < 2; half++)
            for (int i = 0; i < 4; i++)
                s.pan(kL, kR, 0.15 + 0.2 * i, begin + half * 2.5 * kBeat,
                      note(pitch(chord[i]), 1.5, 0.6, {1, 0.4, 0.15, 0.08, 0.04}), 0.14);
        for (int i = 0; i < 8; i++)
            if (const int m = melody[(bar % 2) * 8 + i]; m && bar >= 1)
                s.pan(kL, kR, 0.2, begin + i * kBeat / 2,
                      note(pitch(m), 0.7, 0.22, {1, 0.7, 0.5, 0.35, 0.25, 0.15, 0.1}), 0.16);
        if (!surround) continue;
        const std::size_t around[4] = {kLs, kRs, kRls, kRrs};
        for (int i = 0; i < 4; i++) {
            Mono pad = note(pitch(chord[i] + 12), 4 * kBeat, 9, {1, 0.3, 0.2, 0.1});
            s.add(around[i], begin, fade(std::move(pad), 0.4, 0.4), 0.10);
        }
    }
    if (surround) {
        // The hall: each side's sound again and again, darker and later.
        const std::size_t around[4] = {kLs, kRs, kRls, kRrs};
        const Scene dry = s;
        for (std::size_t i = 0; i < 4; i++) {
            const Mono dark = low_pass(dry.channels[i % 2], 4000);
            for (int n = 1; n < 9; n++)
                s.add(around[i], 0.019 * n + 0.0037 * (static_cast<int>(i) * n % 7) + 0.004 * static_cast<double>(i),
                      dark,
                      0.22 * std::pow(0.78, n) * (n % 2 ? 1 : -1));
        }
    }
    return s;
}

// Rain all around, dialog in the middle, steps from behind to the front, something flying in a circle,
// and an explosion with the LFE channel.
Scene film(const std::string &voices) {
    Scene s(21);
    for (std::size_t c = 0; c < kChannels; c++) {
        if (c == kLfe) continue;
        s.add(c, 0, fade(high_pass(low_pass(noise(21, 30 + static_cast<unsigned>(c)), 5000), 400), 0.5, 1),
              c == kC ? 0.02 : 0.05);
    }
    s.add(kC, 1, load_mono(voices + "/film1.wav"), 0.8);
    const std::size_t way[] = {kRrs, kRrs, kRs, kRs, kR, kR, kC};
    for (std::size_t i = 0; i < std::size(way); i++)
        s.add(way[i], 5 + 0.5 * static_cast<double>(i), burst(0.16, 0.03, 90, 2500, 50 + static_cast<unsigned>(i % 2)), 1.3);
    s.add(kC, 9, load_mono(voices + "/film2.wav"), 0.8);

    const std::size_t circle[] = {kL, kC, kR, kRs, kRrs, kRls, kLs};
    Mono engine = low_pass(noise(5, 60), 1800);
    for (std::size_t i = 0; i < engine.size(); i++) {
        const double t = static_cast<double>(i) / kRate;
        for (int n = 1; n < 12; n++) engine[i] += 0.09 * std::sin(2 * kPi * 95 * n * t + n * n);
        engine[i] *= 0.7 + 0.3 * std::sin(2 * kPi * 13 * t);
    }
    engine = fade(std::move(engine), 0.6, 0.6);
    for (std::size_t i = 0; i < engine.size(); i++) {
        const double turn = static_cast<double>(i) / static_cast<double>(engine.size()) * 14;
        const auto from = static_cast<std::size_t>(turn);
        const double share = turn - static_cast<double>(from);
        const std::size_t to = at(11) + i;
        s.channels[circle[from % 7]][to] += 0.5 * std::cos(share * kPi / 2) * engine[i];
        s.channels[circle[(from + 1) % 7]][to] += 0.5 * std::sin(share * kPi / 2) * engine[i];
    }

    const Mono boom = burst(3.5, 0.7, 25, 900, 70);
    for (const std::size_t c : {kL, kR, kLs, kRs}) s.add(c, 17, boom, c < 2 ? 2.2 : 1.1);
    Mono rumble(at(3));
    for (std::size_t i = 0; i < rumble.size(); i++) {
        const double t = static_cast<double>(i) / kRate;
        rumble[i] = std::sin(2 * kPi * (32 * t + 4 * (1 - std::exp(-3 * t)))) * std::exp(-t * 1.6);
    }
    s.add(kLfe, 17, fade(std::move(rumble), 0.005, 0.3), 0.7);
    return s;
}

// A voice says where it is, once around.
Scene circle(const std::string &voices) {
    const std::pair<std::size_t, const char *> order[] = {{kC, "c"},     {kR, "r"},     {kRs, "rs"}, {kRrs, "rrs"},
                                                          {kRls, "rls"}, {kLs, "ls"}, {kL, "l"}};
    Scene s(9.6);
    double when = 0.1;
    for (const auto &[channel, name] : order) {
        s.add(channel, when, load_mono(voices + "/" + name + ".wav"), 1);
        when += 1.35;
    }
    return s;
}

// ---- Joining

// Integrated loudness, ITU-R BS.1770-4 (coefficients for 48 kHz), of interleaved stereo.
double loudness(const std::vector<float> &stereo) {
    std::vector<double> power(stereo.size() / 2);
    for (std::size_t c = 0; c < 2; c++) {
        double a1 = 0, a2 = 0, b1 = 0, b2 = 0;
        for (std::size_t i = 0; i < power.size(); i++) {
            const double a = static_cast<double>(stereo[2 * i + c]) + 1.69065929318241 * a1 - 0.73248077421585 * a2;
            const double x = 1.53512485958697 * a - 2.69169618940638 * a1 + 1.19839281085285 * a2;
            a2 = a1, a1 = a;
            const double b = x + 1.99004745483398 * b1 - 0.99007225036621 * b2;
            const double y = b - 2 * b1 + b2;
            b2 = b1, b1 = b;
            power[i] += y * y;
        }
    }
    std::vector<double> blocks;
    const std::size_t size = std::min(at(0.4), power.size());
    for (std::size_t from = 0; from + size <= power.size(); from += at(0.1)) {
        double sum = 0;
        for (std::size_t i = 0; i < size; i++) sum += power[from + i];
        blocks.push_back(sum / static_cast<double>(size));
    }
    const auto level = [](double p) { return -0.691 + 10 * std::log10(p + 1e-12); };
    const auto mean_above = [&](double gate) {
        double sum = 0, count = 0;
        for (const double p : blocks)
            if (level(p) > gate) sum += p, count++;
        return count > 0 ? sum / count : 0;
    };
    return level(mean_above(level(mean_above(-70)) - 10));
}

int join(const std::string &path, double wanted, const std::vector<std::string> &items) {
    std::vector<float> all(2 * at(0.5));
    double common = 0;  // the gain of as:
    for (const std::string &item : items) {
        const std::size_t colon = item.find(':');
        const std::string kind = item.substr(0, colon), file = item.substr(colon + 1);
        std::vector<float> clip;
        if (kind == "say") {
            for (const double v : load_mono(file)) clip.insert(clip.end(), 2, static_cast<float>(v));
        } else if (kind == "as" || kind == "match") {
            clip = load(file, 2).samples;
        } else {
            fail("not an item: " + item);
        }
        const double found = loudness(clip);
        double gain = std::pow(10, (wanted - (kind == "say" ? 2 : 0) - found) / 20);
        if (kind == "as") gain = common = common > 0 ? common : gain;
        std::printf("%-60s %6.1f LUFS, gain %+5.1f dB\n", item.c_str(), found, 20 * std::log10(gain));
        for (const float v : clip) all.push_back(static_cast<float>(gain) * v);
        all.insert(all.end(), 2 * at(kind == "say" ? 0.35 : 0.6), 0.0f);
    }
    float peak = 0;
    for (const float v : all) peak = std::max(peak, std::fabs(v));
    const float most = std::pow(10.0f, -3.0f / 20);
    if (peak > most) {
        std::printf("all of it %.1f dB quieter, for the peaks\n", 20 * std::log10(static_cast<double>(peak / most)));
        for (float &v : all) v *= most / peak;
    }
    save(path, all, 2);
    return 0;
}

}  // namespace

int main(int argc, char **argv) {
    const std::vector<std::string> a(argv + 1, argv + argc);
    if (a.size() == 3 && a[0] == "make") {
        music(false).write(a[2] + "/stereo.wav");
        music(true).write(a[2] + "/music.wav");
        film(a[1]).write(a[2] + "/film.wav");
        circle(a[1]).write(a[2] + "/circle.wav");
        return 0;
    }
    if (a.size() == 4 && a[0] == "place") {
        const std::size_t channel = std::strtoul(a[1].c_str(), nullptr, 10);
        if (channel >= kChannels) fail("no such channel");
        const Mono voice = load_mono(a[2]);
        Scene s(static_cast<double>(voice.size()) / kRate + 0.1);
        s.add(channel, 0.05, voice, 1);
        s.write(a[3]);
        return 0;
    }
    if (a.size() >= 4 && a[0] == "join")
        return join(a[1], std::strtod(a[2].c_str(), nullptr), {a.begin() + 3, a.end()});
    std::fputs("see the head of dsp/tools/listening.cpp\n", stderr);
    return 2;
}
