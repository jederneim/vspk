// SPDX-License-Identifier: BSL-1.0
#include "run.h"

#include <time.h>

#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

#include "control.h"
#include "exit_code.h"
#include "interrupt.h"
#include "stats.h"
#include "vspk/router.h"
#include "wav.h"

namespace {

// Gets the callbacks of a router, which come one after the other. After vspk_router_destroy the
// main thread has it to itself.
struct Listener {
    std::FILE *stats = nullptr;
    bool stats_failed = false;
    WavWriter wav;
    bool recording = false;
    bool recording_failed = false;
    bool recording_cut = false;
    Check check;
    vspk_status last{};

    void on_event(const vspk_event &event) {
        last = *event.status;
        check.add(event);
        if (stats) {
            const bool written = std::fprintf(stats, "%s\n", stats_line(event).c_str()) > 0 &&
                                 std::fflush(stats) == 0;
            if (!written && !stats_failed) {
                stats_failed = true;
                std::fputs("vspk: cannot write the statistics\n", stderr);
            }
        }
        if (event.type == VSPK_ROUTER_EVENT_STATUS) return;
        std::fprintf(stderr, "%9.3f %s\n", event.status->seconds, event.message);
    }

    void on_audio(const float *stereo, std::size_t frames, std::uint32_t rate) {
        if (!recording) return;
        if (wav.rate() != 0 && wav.rate() != rate) {
            std::fputs("vspk: the rate has changed; the recording ends here\n", stderr);
            recording = false;
            recording_cut = true;
        } else if (!wav.write(stereo, frames, 2, rate)) {
            std::fputs("vspk: cannot write the recording\n", stderr);
            recording = false;
            recording_failed = true;
        }
    }
};

struct DestroyRouter {
    void operator()(vspk_router *router) const { vspk_router_destroy(router); }
};
struct CloseMonitor {
    void operator()(vspk_monitor *monitor) const { vspk_monitor_close(monitor); }
};

// The downmix of SPEC 5.5 with another gain, as a processor of its own.
void downmix(void *context, const float *in, float *out, uint32_t frames) {
    const float gain = *static_cast<const float *>(context);
    const float side = 0.70710678f * gain;
    for (const float *const end = in + std::size_t{frames} * 8; in < end; in += 8, out += 2) {
        out[0] = gain * in[0] + side * (in[2] + in[4] + in[6]);
        out[1] = gain * in[1] + side * (in[2] + in[5] + in[7]);
    }
}

vspk_result set_gain(vspk_router *router, float gain) {
    static std::unique_ptr<float> used;  // by the processor
    auto next = std::make_unique<float>(gain);
    vspk_processor processor{};
    processor.size = sizeof processor;
    processor.context = next.get();
    processor.process = downmix;
    const vspk_result result = vspk_router_set_processor(router, &processor);
    if (result == VSPK_OK) used = std::move(next);
    return result;
}

void carry_out(vspk_router *router, const std::string &line) {
    const std::optional<ControlCommand> command = parse_control(line);
    if (!command) {
        std::fprintf(stderr, "vspk: not a command: %s\n", line.c_str());
        return;
    }
    vspk_result result = VSPK_OK;
    if (command->hold) result = vspk_router_set_hold(router, *command->hold);
    if (command->gain) result = set_gain(router, *command->gain);
    if (command->mode) {
        std::vector<const char *> apps;
        for (const std::string &app : command->apps) apps.push_back(app.c_str());
        result = vspk_router_set_mode(router, *command->mode, apps.data(), apps.size());
    }
    std::fprintf(stderr, "%s: %s\n", line.c_str(), vspk_result_string(result));
}

int fail(vspk_result result) {
    std::fprintf(stderr, "vspk: %s\n", vspk_result_string(result));
    return exit_code(result);
}

int cannot_open(const std::string &path) {
    std::fprintf(stderr, "vspk: cannot write %s\n", path.c_str());
    return kExitError;
}

}  // namespace

int run_router(const RunOptions &options) {
    Interrupt interrupt;
    Listener listener;
    std::unique_ptr<std::FILE, int (*)(std::FILE *)> stats_file(nullptr, std::fclose);
    if (options.stats == "-") {
        listener.stats = stdout;
    } else if (!options.stats.empty()) {
        stats_file.reset(std::fopen(options.stats.c_str(), "w"));
        listener.stats = stats_file.get();
        if (!listener.stats) return cannot_open(options.stats);
    }
    if (!options.record.empty()) {
        if (!listener.wav.open(options.record)) return cannot_open(options.record);
        listener.recording = true;
    }

    vspk_router_config config;
    vspk_router_config_init(&config);
    config.output_uid = options.device.c_str();
    config.margin_frames = options.margin;
    config.buffer = options.buffer.step;
    config.buffer_frames = options.buffer.frames;
    config.gain = options.gain;
    config.mode = options.mode;
    config.hold_seconds = options.hold;
    std::vector<const char *> apps;
    for (const std::string &app : options.apps) apps.push_back(app.c_str());
    config.bundle_ids = apps.data();
    config.bundle_id_count = apps.size();
    config.context = &listener;
    config.on_event = [](void *context, const vspk_event *event) {
        static_cast<Listener *>(context)->on_event(*event);
    };
    if (listener.recording)
        config.on_audio = [](void *context, const float *stereo, size_t frames, uint32_t rate) {
            static_cast<Listener *>(context)->on_audio(stereo, frames, rate);
        };
    vspk_router *created = nullptr;
    if (const vspk_result result = vspk_router_create(&config, &created); result != VSPK_OK)
        return fail(result);
    std::unique_ptr<vspk_router, DestroyRouter> router(created);
    if (const vspk_result result = vspk_router_start(router.get()); result != VSPK_OK)
        return fail(result);

    {
        ControlReader control;
        if (!options.control.empty() &&
            !control.open(options.control, [&router](const std::string &line) {
                carry_out(router.get(), line);
            })) {
            std::fprintf(stderr, "vspk: not a named pipe: %s\n", options.control.c_str());
            return kExitError;
        }
        interrupt.wait(options.duration.value_or(-1));
    }
    router.reset();

    const vspk_status &s = listener.last;
    std::fprintf(stderr,
                 "late %llu, lost %llu, missed %llu, skipped %llu frames; %llu samples clipped; "
                 "%llu output restarts; latency at most %.1f frames off\n",
                 s.late_frames, s.lost_frames, s.missed_frames, s.skipped_frames,
                 s.clipped_samples, s.output_restarts, listener.check.worst_frames());
    if (!options.record.empty() && (!listener.wav.close() || listener.recording_failed))
        return cannot_open(options.record);
    if (listener.stats_failed) return kExitError;
    if (options.check) {
        std::string failures = listener.check.failures(s);
        if (listener.recording_cut) failures += "the recording ended before the run\n";
        std::fputs(failures.c_str(), stderr);
        if (!failures.empty()) return kExitCheckFailed;
    }
    return kExitOk;
}

int dump(double seconds, const std::string &path) {
    Interrupt interrupt;
    vspk_monitor *opened = nullptr;
    if (const vspk_result result = vspk_monitor_open(&opened); result != VSPK_OK)
        return fail(result);
    std::unique_ptr<vspk_monitor, CloseMonitor> monitor(opened);
    WavWriter wav;
    if (!wav.open(path)) return cannot_open(path);

    constexpr std::size_t kFrames = 4096;
    constexpr std::uint32_t kChannels = 8;
    constexpr double kPause = 0.02;  // the ring holds 0.17 s or more
    std::vector<float> audio(kFrames * kChannels);
    std::uint64_t lost = 0;
    const std::uint64_t begin = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    bool last = false;
    for (;;) {
        std::size_t frames = 0;
        std::uint32_t rate = 0;
        std::uint64_t lost_now = 0;
        const vspk_result result =
            vspk_monitor_read(monitor.get(), audio.data(), kFrames, &frames, &rate, &lost_now);
        lost += lost_now;
        if (frames > 0) {
            if (wav.rate() != 0 && wav.rate() != rate) {
                std::fputs("vspk: the rate has changed; the recording ends here\n", stderr);
                break;
            }
            if (!wav.write(audio.data(), frames, kChannels, rate)) return cannot_open(path);
        }
        if (result != VSPK_OK) {
            wav.close();
            return fail(result);
        }
        if (frames > 0) continue;
        if (last) break;
        const double left =
            seconds - static_cast<double>(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - begin) * 1e-9;
        // Once more after the time is up, for what came during the last pause.
        last = left <= 0 || interrupt.wait(std::fmin(kPause, left));
    }
    if (!wav.close()) return cannot_open(path);
    std::fprintf(stderr, "recorded %llu frames, %.2f s, %llu lost\n", wav.frames(),
                 wav.rate() ? static_cast<double>(wav.frames()) / wav.rate() : 0, lost);
    if (wav.frames() == 0) std::fputs("vspk: nothing has played\n", stderr);
    return wav.frames() > 0 && lost == 0 ? kExitOk : kExitError;
}
