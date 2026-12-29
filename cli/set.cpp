// SPDX-License-Identifier: BSL-1.0
#include "set.h"

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>

#include "exit_code.h"
#include "stats.h"

namespace {

class Control {
public:
    Control() { (void)vspk_control_open(nullptr, &control_); }
    ~Control() { vspk_control_close(control_); }
    Control(const Control &) = delete;
    Control &operator=(const Control &) = delete;
    vspk_control *get() const { return control_; }

private:
    vspk_control *control_ = nullptr;
};

int complain(vspk_result result, const char *why) {
    std::fprintf(stderr, "vspk: %s\n", *why ? why : vspk_result_string(result));
    return exit_code(result);
}

using Fields = std::vector<std::pair<std::string, std::string>>;

void add_fields(void *context, const vspk_control_state *state) {
    const auto add = [&](const char *key, const std::string &value) {
        static_cast<Fields *>(context)->emplace_back(key, value);
    };
    const auto text = [](const char *value) { return value ? json_string(value) : "null"; };
    const auto rendering = [](vspk_rendering r) {
        return json_string(r == VSPK_RENDERING_DOWNMIX ? "downmix" : "binaural");
    };
    const vspk_settings &s = *state->settings;
    add("version", text(state->version));
    add("device", text(s.output));
    add("device_name", text(s.output_name));
    add("mode", json_string(mode_name(s.mode)));
    std::string apps;
    for (std::size_t i = 0; i < s.app_count; i++) apps += (i ? "," : "") + json_string(s.apps[i]);
    add("apps", "[" + apps + "]");
    add("hold", json_number(s.hold_seconds, 3));
    const char *const step = buffer_step_name(s.buffer);
    add("buffer", step ? json_string(step) : std::to_string(s.buffer_frames));
    add("margin", std::to_string(s.margin_frames));
    add("rendering", rendering(s.rendering));
    add("rendering_used", rendering(state->rendering_used));
    add("hrtf", json_string(*s.hrtf ? s.hrtf : "default"));
    add("room", json_number(s.room, 3));
    add("angles", "[" + json_number(s.front_angle, 3) + "," + json_number(s.side_angle, 3) + "," +
                      json_number(s.rear_angle, 3) + "]");
    std::string latencies;
    for (int i = 0; state->status && i < VSPK_BUFFER_STEPS; i++) {
        const std::uint32_t frames = state->status->step_latency_frames[i];
        latencies += (i ? "," : "") + (frames ? std::to_string(frames) : "null");
    }
    add("step_latency", state->status ? "[" + latencies + "]" : "null");
    add("speaker_setup", text(vspk_speaker_setup_name(state->speaker_setup)));
    add("state", state->status ? json_string(state_name(state->status->state)) : "null");
    add("error", text(state->error));
    add("error_time", state->error ? json_number(state->error_time, 0) : "null");
}

}  // namespace

int set_settings(const SetOptions &o) {
    const Control control;
    char why[512] = "";
    if (!o.sofa.empty()) {
        const int file = open(o.sofa.c_str(), O_RDONLY | O_CLOEXEC);
        if (file < 0) {
            std::fprintf(stderr, "vspk: %s: %s\n", o.sofa.c_str(), std::strerror(errno));
            return kExitError;
        }
        const vspk_result result =
            vspk_control_import_hrtf(control.get(), o.hrtf->c_str(), file, why, sizeof why);
        close(file);
        if (result != VSPK_OK) return complain(result, why);
    }
    vspk_settings s{};
    s.size = sizeof s;
    std::uint32_t which = 0;
    std::vector<const char *> apps;
    if (o.device) which |= VSPK_SETTING_OUTPUT, s.output = o.device->c_str();
    if (o.mode) which |= VSPK_SETTING_MODE, s.mode = *o.mode;
    if (o.apps) {
        for (const std::string &app : *o.apps) apps.push_back(app.c_str());
        which |= VSPK_SETTING_APPS, s.apps = apps.data(), s.app_count = apps.size();
    }
    if (o.hold) which |= VSPK_SETTING_HOLD, s.hold_seconds = *o.hold;
    if (o.buffer) which |= VSPK_SETTING_BUFFER, s.buffer = o.buffer->step, s.buffer_frames = o.buffer->frames;
    if (o.margin) which |= VSPK_SETTING_MARGIN, s.margin_frames = *o.margin;
    if (o.rendering) which |= VSPK_SETTING_RENDERING, s.rendering = *o.rendering;
    if (o.hrtf) which |= VSPK_SETTING_HRTF, s.hrtf = o.hrtf->c_str();
    if (o.room) which |= VSPK_SETTING_ROOM, s.room = *o.room;
    if (o.angles) {
        which |= VSPK_SETTING_FRONT_ANGLE | VSPK_SETTING_SIDE_ANGLE | VSPK_SETTING_REAR_ANGLE;
        s.front_angle = o.angles->front;
        s.side_angle = o.angles->side;
        s.rear_angle = o.angles->rear;
    }
    const vspk_result result = vspk_control_set(control.get(), &s, which, why, sizeof why);
    if (result != VSPK_OK) return complain(result, why);
    // They are taken, but something else may be wrong.
    (void)vspk_control_get_state(
        control.get(),
        [](void *, const vspk_control_state *state) {
            if (state->error) std::fprintf(stderr, "vspk: warning: %s\n", state->error);
        },
        nullptr);
    return kExitOk;
}

std::vector<std::pair<std::string, std::string>> daemon_fields() {
    const Control control;
    Fields fields;
    (void)vspk_control_get_state(control.get(), add_fields, &fields);
    return fields;
}
