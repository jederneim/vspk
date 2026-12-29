// SPDX-License-Identifier: BSL-1.0
//
// The C API: checks the arguments and keeps exceptions from crossing the boundary. They can only
// mean that memory has run out; on the router's queues that ends the process.

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <memory>
#include <new>
#include <string>
#include <utility>
#include <vector>

#include "apps.h"
#include "broker_link.h"
#include "core_audio.h"
#include "handle.h"
#include "power.h"
#include "host_clock.h"
#include "latency.h"
#include "monitor.h"
#include "offset_file.h"
#include "vspk/router.h"

struct vspk_outputs_watch {
    vspk::CoreAudioSystem system;
    ~vspk_outputs_watch() { system.watch(nullptr); }
};
struct vspk_monitor {
    vspk::Monitor monitor;
};

namespace {

constexpr float kMaxGain = 16;

template <typename Function>
vspk_result guarded(Function function) noexcept {
    try {
        return function();
    } catch (...) {
        return VSPK_ERROR_OUTPUT;
    }
}

// Fills in as much as the caller's version of the struct holds.
template <typename T>
bool copy_out(const T &from, T *to) {
    if (!to || to->size < sizeof to->size) return false;
    const std::size_t size = std::min(to->size, sizeof from);
    std::memcpy(to, &from, size);
    to->size = size;
    return true;
}

// Takes the caller's version of a struct; what it does not have keeps the default. A larger one
// comes from a newer header and may ask for something unknown here.
template <typename T>
bool copy_in(const T *from, T *to) {
    if (!from || from->size < sizeof from->size || from->size > sizeof *to) return false;
    std::memcpy(to, from, from->size);
    to->size = sizeof *to;
    return true;
}

bool valid_hold(double seconds) { return seconds >= 0 && seconds <= VSPK_MAX_HOLD_SECONDS; }

// The bundle identifiers count only in VSPK_MODE_APPS. False if mode or list is wrong.
bool copy_mode(vspk_mode mode, const char *const *ids, std::size_t count,
               std::vector<std::string> *apps) {
    if (mode == VSPK_MODE_ALWAYS || mode == VSPK_MODE_ON_DEMAND) return true;
    if (mode != VSPK_MODE_APPS || (count > 0 && !ids)) return false;
    for (std::size_t i = 0; i < count; i++) {
        if (!ids[i] || !*ids[i]) return false;
        apps->emplace_back(ids[i]);
    }
    return true;
}

class CProcessor final : public vspk::Processor {
public:
    explicit CProcessor(const vspk_processor &p)
        : p_(p),
          // The header demands of the caller what the type demands here.
          process_(reinterpret_cast<Process>(p.process)) {}

    void prepare(double sample_rate, std::uint32_t max_frames) override {
        if (p_.prepare) p_.prepare(p_.context, sample_rate, max_frames);
    }
    bool slow_to_prepare() const override { return p_.prepare != nullptr; }
    std::uint32_t latency_frames() const override {
        return p_.latency_frames ? p_.latency_frames(p_.context) : 0;
    }
    void process(const float *in, float *out, std::uint32_t frames) VSPK_REALTIME override {
        process_(p_.context, in, out, frames);
    }

private:
    using Process = void (*)(void *, const float *, float *, std::uint32_t) VSPK_REALTIME;
    vspk_processor p_;
    Process process_;
};

}  // namespace

const char *vspk_result_string(vspk_result result) {
    switch (result) {
    case VSPK_OK: return "ok";
    case VSPK_ERROR_ARGUMENT: return "invalid argument";
    case VSPK_ERROR_STATE: return "not possible while the router runs";
    case VSPK_ERROR_UNSUPPORTED: return "not implemented yet";
    case VSPK_ERROR_DEVICE_NOT_FOUND: return "no such output device";
    case VSPK_ERROR_DEVICE_REFUSED: return "this device cannot be the output";
    case VSPK_ERROR_OUTPUT: return "the output device cannot be started";
    case VSPK_ERROR_NO_BROKER: return "no answer from the broker (is Virtual Speakers installed?)";
    case VSPK_ERROR_REFUSED: return "the broker refuses this program";
    case VSPK_ERROR_BUSY: return "another router is running";
    case VSPK_ERROR_NO_DAEMON: return "no answer from the daemon";
    case VSPK_ERROR_VERSION: return "the daemon has another version";
    case VSPK_ERROR_SAVE: return "the settings cannot be saved";
    }
    return "unknown error";
}

vspk_result vspk_list_outputs(vspk_output_callback callback, void *context) {
    if (!callback) return VSPK_ERROR_ARGUMENT;
    return guarded([&] {
        for (const vspk::OutputDevice &d : vspk::CoreAudioSystem().outputs()) {
            const vspk_output output = {d.uid.c_str(),  d.name.c_str(),   d.rate,
                                        d.rates.data(), d.rates.size(), d.has_input};
            callback(context, &output);
        }
        return VSPK_OK;
    });
}

vspk_result vspk_outputs_watch_begin(void (*changed)(void *), void *context,
                                     vspk_outputs_watch **out) {
    if (!out) return VSPK_ERROR_ARGUMENT;
    *out = nullptr;
    if (!changed) return VSPK_ERROR_ARGUMENT;
    return guarded([&] {
        auto watch = std::make_unique<vspk_outputs_watch>();
        watch->system.watch([changed, context] { changed(context); });
        *out = watch.release();
        return VSPK_OK;
    });
}

void vspk_outputs_watch_end(vspk_outputs_watch *watch) { delete watch; }

void vspk_router_config_init(vspk_router_config *config) {
    if (!config) return;
    *config = {};
    config->size = sizeof *config;
    config->mode = VSPK_MODE_ON_DEMAND;
    config->margin_frames = vspk::kDefaultMarginFrames;
    config->gain = vspk::kDefaultDownmixGain;
    config->hold_seconds = vspk::kDefaultHoldSeconds;
}

vspk_result vspk::create_router(const vspk_router_config *config, const std::string &service,
                                const std::function<RouterSystems(const BufferChoice &, std::uint32_t)> &systems,
                                vspk_router **out) {
    if (!out) return VSPK_ERROR_ARGUMENT;
    *out = nullptr;
    vspk_router_config c;
    vspk_router_config_init(&c);
    if (!copy_in(config, &c) || !c.output_uid || !*c.output_uid || !(c.gain >= 0) ||
        !(c.gain <= kMaxGain) || !valid_hold(c.hold_seconds) || c.buffer < VSPK_BUFFER_FRAMES ||
        c.buffer > VSPK_BUFFER_STABLE)
        return VSPK_ERROR_ARGUMENT;
    return guarded([&] {
        Router::Options options;
        if (!copy_mode(c.mode, c.bundle_ids, c.bundle_id_count, &options.apps))
            return VSPK_ERROR_ARGUMENT;
        options.mode = c.mode;
        options.hold_seconds = c.hold_seconds;
        options.output_uid = c.output_uid;
        options.margin_frames = c.margin_frames;
        options.buffer = c.buffer;
        options.gain = c.gain;
        options.wait = c.wait;
        options.service = service;
        void *const context = c.context;
        if (const vspk_event_callback on_event = c.on_event)
            options.on_event = [on_event, context](vspk_event_type type, const std::string &message,
                                                   const vspk_status &status) {
                const vspk_event event = {type, message.c_str(), &status};
                on_event(context, &event);
            };
        if (const vspk_audio_callback on_audio = c.on_audio)
            options.on_audio = [on_audio, context](const float *stereo, std::size_t frames,
                                                   std::uint32_t rate) {
                on_audio(context, stereo, frames, rate);
            };
        auto offsets = std::make_unique<OffsetFile>(c.offsets_path ? c.offsets_path
                                                                   : OffsetFile::default_path());
        RouterSystems s = systems({c.buffer, c.buffer_frames}, c.margin_frames);
        *out = new vspk_router{{std::move(options), std::move(s.audio), std::move(s.power),
                                std::move(s.apps), std::move(offsets)}};
        return VSPK_OK;
    });
}

vspk_result vspk_router_create(const vspk_router_config *config, vspk_router **out) {
    return vspk::create_router(
        config, VSPK_BROKER_SERVICE,
        [](const vspk::BufferChoice &buffer, std::uint32_t margin_frames) {
            return vspk::RouterSystems{std::make_unique<vspk::CoreAudioSystem>(buffer, margin_frames),
                                       vspk::make_power_system(), vspk::make_app_system()};
        },
        out);
}

vspk_result vspk_router_start(vspk_router *router) {
    if (!router) return VSPK_ERROR_ARGUMENT;
    return guarded([&] { return router->router.start(); });
}

void vspk_router_stop(vspk_router *router) {
    if (router) router->router.stop();
}

void vspk_router_destroy(vspk_router *router) { delete router; }

vspk_result vspk_router_set_output(vspk_router *router, const char *output_uid) {
    if (!router || !output_uid || !*output_uid) return VSPK_ERROR_ARGUMENT;
    return guarded([&] { return router->router.set_output(output_uid); });
}

vspk_result vspk_router_set_mode(vspk_router *router, vspk_mode mode, const char *const *bundle_ids,
                                 size_t bundle_id_count) {
    if (!router) return VSPK_ERROR_ARGUMENT;
    return guarded([&] {
        std::vector<std::string> apps;
        if (!copy_mode(mode, bundle_ids, bundle_id_count, &apps)) return VSPK_ERROR_ARGUMENT;
        router->router.set_mode(mode, std::move(apps));
        return VSPK_OK;
    });
}

vspk_result vspk_router_set_hold(vspk_router *router, double seconds) {
    if (!router || !valid_hold(seconds)) return VSPK_ERROR_ARGUMENT;
    return guarded([&] {
        router->router.set_hold(seconds);
        return VSPK_OK;
    });
}

vspk_result vspk_router_set_processor(vspk_router *router, const vspk_processor *processor) {
    if (!router) return VSPK_ERROR_ARGUMENT;
    return guarded([&] {
        vspk_processor p{};
        if (processor && (!copy_in(processor, &p) || !p.process)) return VSPK_ERROR_ARGUMENT;
        router->router.set_processor(processor ? std::make_unique<CProcessor>(p) : nullptr);
        return VSPK_OK;
    });
}

vspk_result vspk_router_get_levels(vspk_router *router, vspk_levels *levels) {
    if (!router || !levels || levels->size < sizeof levels->size) return VSPK_ERROR_ARGUMENT;
    float taken[vspk::kLevels];
    router->router.take_levels(taken);
    vspk_levels all{};
    static_assert(std::size(taken) == std::size(all.input) + std::size(all.output));
    std::copy(taken, taken + std::size(all.input), all.input);
    std::copy(taken + std::size(all.input), std::end(taken), all.output);
    copy_out(all, levels);
    return VSPK_OK;
}

vspk_result vspk_router_get_status(vspk_router *router, vspk_status *status) {
    if (!router || !status || status->size < sizeof status->size) return VSPK_ERROR_ARGUMENT;
    copy_out(router->router.status(), status);
    return VSPK_OK;
}

vspk_result vspk_unconfigure(void) { return vspk::unconfigure(VSPK_BROKER_SERVICE); }

vspk_result vspk::unconfigure(const std::string &service) {
    vspk_attachment attachment;
    const vspk_result result =
        attach_result(attach_to_broker(service, VSPK_ROLE_ROUTER, &attachment));
    if (result != VSPK_OK) return result;
    vspk_record_writer writer;
    vspk_record_writer_init(&writer, vspk::host_now());
    const vspk_config none{};
    vspk_config_store(attachment.shared, &writer, &none);
    // If the broker's queue is full, it still sees the change when this router goes away.
    vspk_client_notify(&attachment);
    vspk_client_detach(&attachment);
    return VSPK_OK;
}

vspk_result vspk_monitor_open(vspk_monitor **out) {
    if (!out) return VSPK_ERROR_ARGUMENT;
    *out = nullptr;
    vspk_attachment attachment;
    const vspk_result result = vspk::attach_result(
        vspk::attach_to_broker(VSPK_BROKER_SERVICE, VSPK_ROLE_MONITOR, &attachment));
    if (result != VSPK_OK) return result;
    *out = new (std::nothrow) vspk_monitor{vspk::Monitor(attachment)};
    if (*out) return VSPK_OK;
    vspk_client_detach(&attachment);
    return VSPK_ERROR_NO_BROKER;
}

void vspk_monitor_close(vspk_monitor *monitor) { delete monitor; }

vspk_result vspk_monitor_get_status(vspk_monitor *monitor, vspk_system_status *status) {
    if (!monitor || !status || status->size < sizeof status->size) return VSPK_ERROR_ARGUMENT;
    vspk_system_status all;
    if (!monitor->monitor.status(&all)) return VSPK_ERROR_NO_BROKER;
    copy_out(all, status);
    return VSPK_OK;
}

vspk_result vspk_monitor_read(vspk_monitor *monitor, float *audio, size_t max_frames,
                              size_t *frames, uint32_t *sample_rate, uint64_t *lost_frames) {
    if (!monitor || !audio || !frames || !sample_rate) return VSPK_ERROR_ARGUMENT;
    return monitor->monitor.read(audio, max_frames, frames, sample_rate, lost_frames)
               ? VSPK_OK
               : VSPK_ERROR_NO_BROKER;
}
