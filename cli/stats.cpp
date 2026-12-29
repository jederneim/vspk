// SPDX-License-Identifier: BSL-1.0
#include "stats.h"

#include <cmath>
#include <cstdio>

namespace {

const char *event_name(vspk_event_type type) {
    switch (type) {
    case VSPK_ROUTER_EVENT_STATUS: return "status";
    case VSPK_ROUTER_EVENT_STATE: return "state";
    case VSPK_ROUTER_EVENT_SOUND_STARTED: return "start";
    case VSPK_ROUTER_EVENT_SOUND_REPLACED: return "replaced";
    case VSPK_ROUTER_EVENT_RESTARTED: return "restart";
    case VSPK_ROUTER_EVENT_ERROR: return "error";
    }
    return "?";
}

const char *source_name(vspk_offset_source source) {
    switch (source) {
    case VSPK_OFFSET_NONE: return "none";
    case VSPK_OFFSET_SAVED: return "saved";
    case VSPK_OFFSET_MEASURED: return "measured";
    }
    return "?";
}

}  // namespace

std::string json_string(const std::string &text) {
    std::string out = "\"";
    for (const char c : text) {
        const auto byte = static_cast<unsigned char>(c);
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (byte < 0x20) {
            char escaped[8];
            std::snprintf(escaped, sizeof escaped, "\\u%04x", byte);
            out += escaped;
        } else {
            out += c;
        }
    }
    return out + '"';
}

std::string json_number(double value, int decimals) {
    if (!std::isfinite(value)) return "null";
    char text[400];
    std::snprintf(text, sizeof text, "%.*f", decimals, value);
    return text;
}

const char *state_name(vspk_state state) {
    switch (state) {
    case VSPK_STATE_STOPPED: return "stopped";
    case VSPK_STATE_STARTING: return "starting";
    case VSPK_STATE_RUNNING: return "running";
    case VSPK_STATE_MISSING: return "missing";
    case VSPK_STATE_IDLE: return "idle";
    case VSPK_STATE_BUSY: return "busy";
    }
    return "?";
}

const char *mode_name(vspk_mode mode) {
    switch (mode) {
    case VSPK_MODE_ALWAYS: return "always";
    case VSPK_MODE_ON_DEMAND: return "on-demand";
    case VSPK_MODE_APPS: return "apps";
    }
    return "?";
}

const char *buffer_step_name(vspk_buffer step) {
    switch (step) {
    case VSPK_BUFFER_LOW_LATENCY: return "low-latency";
    case VSPK_BUFFER_STANDARD: return "standard";
    case VSPK_BUFFER_STABLE: return "stable";
    case VSPK_BUFFER_FRAMES: break;
    }
    return nullptr;
}

std::string stats_line(const vspk_event &event) {
    const vspk_status &s = *event.status;
    std::string line = "{";
    const auto add = [&line](const char *key, const std::string &value) {
        if (line.size() > 1) line += ',';
        line += '"';
        line += key;
        line += "\":";
        line += value;
    };
    const auto count = [](std::uint64_t value) { return std::to_string(value); };
    const auto flag = [](bool value) { return std::string(value ? "true" : "false"); };
    add("event", json_string(event_name(event.type)));
    add("time", json_number(s.seconds, 3));
    if (*event.message) add("message", json_string(event.message));
    add("mode", json_string(mode_name(s.mode)));
    add("state", json_string(state_name(s.state)));
    add("attached", flag(s.attached));
    add("playing", flag(s.playing));
    add("rate", count(s.sample_rate));
    add("buffer", count(s.buffer_frames));
    add("target", count(s.target_latency_frames));
    add("reported", count(s.reported_latency_frames));
    add("latency", json_number(s.latency_frames, 2));
    add("offset_ppm", json_number(s.offset_ppm, 3));
    add("offset_source", json_string(source_name(s.offset_source)));
    add("correction_ppm", json_number(s.correction_ppm, 3));
    add("callbacks", count(s.callbacks));
    add("start", count(s.start_number));
    add("placements", count(s.placements));
    add("spare", std::to_string(s.spare_frames));
    add("ahead", s.least_ahead_frames == INT64_MAX ? "null" : std::to_string(s.least_ahead_frames));
    add("late", count(s.late_frames));
    add("lost", count(s.lost_frames));
    add("missed", count(s.missed_frames));
    add("skipped", count(s.skipped_frames));
    add("clipped", count(s.clipped_samples));
    add("restarts", count(s.output_restarts));
    add("recording_lost", count(s.recording_lost_frames));
    return line + '}';
}

void Check::add(const vspk_event &event) {
    const vspk_status &s = *event.status;
    if (s.state == VSPK_STATE_RUNNING) played_ = true;
    // Off on purpose. After that the output may take a moment to start.
    if (s.state == VSPK_STATE_IDLE) {
        played_ = false;
        idled_ = true;
        starting_ = 0;
    } else if (s.state == VSPK_STATE_STARTING) {
        if (event.type == VSPK_ROUTER_EVENT_STATUS) starting_++;
    } else {
        starting_ = 0;
    }
    if (trouble_.empty()) {
        if (event.type == VSPK_ROUTER_EVENT_ERROR) trouble_ = event.message;
        // The state is "stopped" at the end and in a sleep; the output's restart after that counts.
        else if ((played_ && s.state != VSPK_STATE_RUNNING && s.state != VSPK_STATE_STOPPED) ||
                 (idled_ && s.state == VSPK_STATE_MISSING) || starting_ > kMaxStarting)
            trouble_ = std::string("the output was ") + state_name(s.state);
    }
    if (event.type != VSPK_ROUTER_EVENT_STATUS || !std::isfinite(s.latency_frames) ||
        s.sample_rate == 0)
        return;
    const double frames = s.latency_frames - s.target_latency_frames;
    if (std::fabs(frames / s.sample_rate) <= std::fabs(worst_seconds_)) return;
    worst_frames_ = frames;
    worst_seconds_ = frames / s.sample_rate;
}

std::string Check::failures(const vspk_status &last) const {
    std::string text;
    const auto fail = [&text](const std::string &what) { text += what + "\n"; };
    if (last.callbacks == 0 && !idled_) fail("the output never played");
    if (!trouble_.empty()) fail(trouble_);
    if (last.late_frames) fail(std::to_string(last.late_frames) + " late frames");
    if (last.lost_frames) fail(std::to_string(last.lost_frames) + " lost frames");
    if (last.missed_frames) fail(std::to_string(last.missed_frames) + " missed frames");
    if (last.output_restarts) fail(std::to_string(last.output_restarts) + " output restarts");
    if (last.recording_lost_frames)
        fail(std::to_string(last.recording_lost_frames) + " frames missing in the recording");
    if (std::fabs(worst_seconds_) > kMaxLatencyError)
        fail("the latency was " + json_number(worst_seconds_ * 1000, 2) + " ms off its target");
    return text;
}
