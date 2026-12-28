// SPDX-License-Identifier: BSL-1.0
#include "render.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>

#include "convolver.h"
#include "downmix.h"
#include "exit_code.h"
#include "hrtf.h"
#include "ir_builder.h"
#include "render_settings.h"
#include "wav.h"
#include "wav_reader.h"

namespace {

constexpr std::uint32_t kFrames = 512;

int usage(const std::string &why) {
    if (!why.empty()) std::fprintf(stderr, "vspk: %s\n", why.c_str());
    std::fputs("usage: vspk render --hrtf FILE [options] IN.wav OUT.wav\n"
               "IN.wav has 8 channels in the device's order (L R C LFE Ls Rs Rls Rrs), or the first 1 to\n"
               "7 of them; the rate stays. FILE is in the internal format (vspk import-hrtf).\n"
               "  --room none|synthetic|FILE   the room, default synthetic; FILE holds room responses\n"
               "  --set NAME=VALUE             repeatable, see below\n"
               "  --downmix                    the plain downmix instead, delayed as the binaural\n"
               "                               rendering is\n"
               "Values of --set and their defaults:\n",
               stderr);
    const vspk::RenderSettings defaults;
    for (const vspk::RenderParameter &p : vspk::render_parameters())
        std::fprintf(stderr, "  %-21s %-6g (%g to %g)\n", p.name, defaults.*p.value, p.low, p.high);
    return kExitUsage;
}

int fail(const std::string &what, const std::string &why) {
    std::fprintf(stderr, "vspk: %s: %s\n", what.c_str(), why.c_str());
    return kExitError;
}

double db(double x) { return 20 * std::log10(std::max(x, 1e-10)); }

}  // namespace

int render(const std::vector<std::string> &arguments) {
    std::string hrtf_path, room_path, error;
    std::vector<std::string> files;
    vspk::RenderSettings settings;
    bool downmix = false;
    for (std::size_t i = 0; i < arguments.size(); i++) {
        const std::string &a = arguments[i];
        if (a == "--downmix") {
            downmix = true;
        } else if (a == "--hrtf" || a == "--room" || a == "--set") {
            if (++i == arguments.size()) return usage(a + " needs a value");
            const std::string &value = arguments[i];
            if (a == "--hrtf") {
                hrtf_path = value;
            } else if (a == "--room") {
                settings.room = value == "none"        ? vspk::RoomKind::kNone
                                : value == "synthetic" ? vspk::RoomKind::kSynthetic
                                                       : vspk::RoomKind::kMeasured;
                if (settings.room == vspk::RoomKind::kMeasured) room_path = value;
            } else {
                const std::size_t equals = value.find('=');
                char *end = nullptr;
                const double number =
                    equals == std::string::npos ? 0 : std::strtod(value.c_str() + equals + 1, &end);
                if (!end || *end || end == value.c_str() + equals + 1)
                    return usage("--set needs NAME=VALUE");
                if (!vspk::set_render_parameter(&settings, value.substr(0, equals), number, &error))
                    return usage(error);
            }
        } else if (!a.empty() && a[0] == '-') {
            return usage("unexpected: " + a);
        } else {
            files.push_back(a);
        }
    }
    if (files.size() != 2 || (hrtf_path.empty() && !downmix)) return usage("");

    const auto wav = read_wav(files[0], &error);
    if (!wav) return fail(files[0], error);
    if (wav->channels > VSPK_CHANNELS) return fail(files[0], "more than 8 channels");
    std::unique_ptr<vspk::Processor> processor;
    std::size_t tail = 0;
    auto delay = static_cast<std::size_t>(std::lround(settings.lead_ms / 1000 * wav->rate));
    if (downmix) {
        processor = std::make_unique<vspk::Downmix>(static_cast<float>(settings.gain));
    } else {
        delay = 0;
        const auto hrtf = vspk::read_hrtf_file(hrtf_path, &error);
        if (!hrtf) return fail(hrtf_path, error);
        std::optional<vspk::Hrtf> room;
        if (!room_path.empty() && !(room = vspk::read_hrtf_file(room_path, &error)))
            return fail(room_path, error);
        vspk::BuildInfo info;
        const auto start = std::chrono::steady_clock::now();
        auto responses = vspk::build_impulse_responses(*hrtf, room ? &*room : nullptr, settings,
                                                       wav->rate, &error, &info);
        if (!responses) return fail(hrtf_path, error);
        const std::chrono::duration<double> took = std::chrono::steady_clock::now() - start;
        std::printf("responses: %.0f ms long, computed in %.0f ms, latency %u frames\n",
                    info.seconds * 1000, took.count() * 1000, responses->latency_frames);
        std::printf("largest possible output: %+.1f dB left, %+.1f dB right\n", db(info.worst_case[0]),
                    db(info.worst_case[1]));
        if (settings.room != vspk::RoomKind::kNone)
            std::printf("room relative to the direct sound: front %.1f, center %.1f, side %.1f, rear %.1f dB\n",
                        info.room_db[0], info.room_db[2], info.room_db[4], info.room_db[6]);
        tail = static_cast<std::size_t>(info.seconds * wav->rate);
        processor = std::make_unique<vspk::Convolver>(
            std::make_shared<const vspk::ImpulseResponses>(std::move(*responses)));
    }
    processor->prepare(wav->rate, kFrames);

    WavWriter out;
    if (!out.open(files[1])) return fail(files[1], "cannot write the file");
    std::vector<float> in(kFrames * VSPK_CHANNELS), stereo(kFrames * 2);
    const std::size_t total = wav->frames() + tail + delay;
    float peak = 0;
    std::size_t clipped = 0;
    for (std::size_t done = 0; done < total; done += kFrames) {
        const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(kFrames, total - done));
        std::fill(in.begin(), in.end(), 0.0f);
        for (std::size_t f = 0; f < n; f++) {
            const std::size_t at = done + f;
            if (at < delay || at - delay >= wav->frames()) continue;
            for (std::size_t c = 0; c < wav->channels; c++)
                in[f * VSPK_CHANNELS + c] = wav->samples[(at - delay) * wav->channels + c];
        }
        processor->process(in.data(), stereo.data(), n);
        for (std::size_t i = 0; i < std::size_t{n} * 2; i++) {
            peak = std::max(peak, std::fabs(stereo[i]));
            if (std::fabs(stereo[i]) > 1) clipped++;
        }
        if (!out.write(stereo.data(), n, 2, wav->rate)) return fail(files[1], "cannot write the file");
    }
    if (!out.close()) return fail(files[1], "cannot write the file");
    std::printf("peak: %+.1f dB, %zu samples above 0 dB (kept in the file; the router clips them)\n",
                db(static_cast<double>(peak)), clipped);
    return kExitOk;
}
