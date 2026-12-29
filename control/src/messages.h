// SPDX-License-Identifier: BSL-1.0
//
// The messages between the daemon and its clients (docs/SPEC.md 12), and what they carry. Both sides take
// what they get for foreign data: a wrong type, range or size makes the whole message invalid.
#pragma once

#include <xpc/xpc.h>

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "vspk/control.h"
#include "xpc_ref.h"

namespace vspk {

inline constexpr const char *kDaemonService = "io.github.jederneim.vspk.router";
inline constexpr std::uint64_t kControlVersion = 4;

// Every message has the version. A request has kRequest and is answered with kResult (a vspk_result) and,
// if that is not VSPK_OK, kMessage. A subscriber gets messages with kState, kOutputs or kLevels, any of
// them, and answers each one: until then it gets no other.
namespace key {
inline constexpr const char *kVersion = "version";
inline constexpr const char *kRequest = "request";
inline constexpr const char *kResult = "result";
inline constexpr const char *kMessage = "message";
inline constexpr const char *kState = "state";
inline constexpr const char *kOutputs = "outputs";
inline constexpr const char *kLevels = "levels";    // of a subscription: whether they are wanted
inline constexpr const char *kChanges = "changes";
inline constexpr const char *kName = "name";
inline constexpr const char *kFile = "file";
}  // namespace key

inline constexpr const char *kRequestState = "state";
inline constexpr const char *kRequestOutputs = "outputs";
inline constexpr const char *kRequestSet = "set";
inline constexpr const char *kRequestImport = "import-hrtf";
inline constexpr const char *kRequestDelete = "delete-hrtf";
inline constexpr const char *kRequestResetSetup = "reset-speaker-setup";
inline constexpr const char *kRequestSubscribe = "subscribe";

inline constexpr std::size_t kMaxUid = 1024;  // bytes, and so on
inline constexpr std::size_t kMaxApps = 256;
inline constexpr std::size_t kMaxBundleId = 255;
inline constexpr std::size_t kMaxHrtfName = 128;
inline constexpr std::size_t kMaxText = 4096;
inline constexpr std::size_t kMaxList = 1024;  // outputs, HRTFs, rates
inline constexpr double kMaxHold = 86400;
inline constexpr std::uint32_t kMinBuffer = 14;
inline constexpr std::uint32_t kMaxFramesSetting = 16384;  // buffer and margin

// What belongs to one HRTF, and changes with it.
struct HrtfValues {
    double room = 0.5;
    double front_angle = VSPK_FRONT_ANGLE_DEFAULT;
    double side_angle = VSPK_SIDE_ANGLE_DEFAULT;
    double rear_angle = VSPK_REAR_ANGLE_DEFAULT;
    friend bool operator==(const HrtfValues &, const HrtfValues &) = default;
};

// The IO buffer of the output: a step, whose frames follow the rate, or a number of frames. In a message, in the
// file and for the CLI it is one value, either the name of the step or the number.
struct Buffer {
    vspk_buffer step = VSPK_BUFFER_STANDARD;
    std::uint32_t frames = 0;  // only for VSPK_BUFFER_FRAMES
    friend bool operator==(const Buffer &, const Buffer &) = default;
};

struct Settings {
    std::string output;  // empty = none
    std::string output_name;
    vspk_mode mode = VSPK_MODE_ON_DEMAND;
    std::vector<std::string> apps;
    double hold = 10;
    Buffer buffer;
    std::uint32_t margin = 256;
    vspk_rendering rendering = VSPK_RENDERING_BINAURAL;
    std::string hrtf;  // empty = the one that is shipped
    HrtfValues values;  // of this one
    // Of the others that have been in use. Only the daemon and its file have them; a message has them in
    // State::hrtfs.
    std::map<std::string, HrtfValues> others;

    // The defaults for one that has never been in use.
    HrtfValues values_of(const std::string &name) const;
    void set_values_of(const std::string &name, const HrtfValues &values);
    // Its values come with it, and those of the present one are kept.
    void choose_hrtf(const std::string &name);
    friend bool operator==(const Settings &, const Settings &) = default;
};

// What a value of a setting must be, also in the file.
bool valid_output(const std::string &uid);  // not empty
bool valid_mode(std::int64_t mode);
bool valid_apps(const std::vector<std::string> &apps);
bool valid_hold(double seconds);
bool valid_buffer(std::int64_t frames);  // not 0
bool valid_margin(std::int64_t frames);
bool valid_rendering(std::int64_t rendering);
bool valid_hrtf(const std::string &name);  // a plain name, no path; or empty
bool valid_room(double amount);
bool valid_front_angle(double degrees);
bool valid_side_angle(double degrees);
bool valid_rear_angle(double degrees);
bool valid_utf8(const std::string &text);

// The name of a step; empty for VSPK_BUFFER_FRAMES and what is no step.
std::string buffer_step_name(vspk_buffer step);
std::optional<vspk_buffer> buffer_step(const std::string &name);

// What a client wants to change. An output that is an empty string means none. The room and the angles are
// for of_hrtf, if that is there, else for the HRTF that is chosen then. Not both hrtf and of_hrtf.
struct Changes {
    std::optional<std::string> output;
    std::optional<vspk_mode> mode;
    std::optional<std::vector<std::string>> apps;
    std::optional<double> hold;
    std::optional<Buffer> buffer;
    std::optional<std::uint32_t> margin;
    std::optional<vspk_rendering> rendering;
    std::optional<std::string> hrtf;
    std::optional<std::string> of_hrtf;
    std::optional<double> room;
    std::optional<double> front_angle;
    std::optional<double> side_angle;
    std::optional<double> rear_angle;
    void apply(Settings *settings) const;  // without the name of the output
};

struct HrtfInfo {
    std::string name;
    bool shipped = false;
    HrtfValues values;
};

struct State {
    std::string version;
    Settings settings;
    std::optional<vspk_status> status;
    vspk_rendering rendering_used = VSPK_RENDERING_DOWNMIX;
    std::string error;  // empty = none
    double error_time = 0;
    std::vector<HrtfInfo> hrtfs;
    vspk_speaker_setup speaker_setup = VSPK_SPEAKERS_UNKNOWN;
};

struct OutputInfo {
    std::string uid, name;
    std::uint32_t rate = 0;
    std::vector<std::uint32_t> rates;
    bool has_input = false;
    friend bool operator==(const OutputInfo &, const OutputInfo &) = default;
};

XpcRef encode(const Changes &changes);
XpcRef encode(const State &state);
XpcRef encode(const std::vector<OutputInfo> &outputs);
XpcRef encode(const vspk_levels &levels);

// False if it is not valid; *out is then undefined. *why names what is wrong.
bool decode(xpc_object_t from, Changes *out, std::string *why);
bool decode(xpc_object_t from, State *out);
bool decode(xpc_object_t from, std::vector<OutputInfo> *out);
bool decode(xpc_object_t from, vspk_levels *out);

// The entry of a dictionary if it is a string of at most this size.
std::optional<std::string> string_entry(xpc_object_t dictionary, const char *key, std::size_t most);

// Calls take() with the C API's view of these.
template <typename Take>
void with_c_state(const State &s, Take take) {
    std::vector<const char *> apps;
    for (const std::string &app : s.settings.apps) apps.push_back(app.c_str());
    std::vector<vspk_hrtf> hrtfs;
    for (const HrtfInfo &h : s.hrtfs) hrtfs.push_back({h.name.c_str(), h.shipped, h.values.room, h.values.front_angle,
                         h.values.side_angle, h.values.rear_angle});
    vspk_settings settings{};
    settings.size = sizeof settings;
    settings.output = s.settings.output.empty() ? nullptr : s.settings.output.c_str();
    settings.output_name =
        s.settings.output.empty() || s.settings.output_name.empty() ? nullptr
                                                                    : s.settings.output_name.c_str();
    settings.mode = s.settings.mode;
    settings.apps = apps.data();
    settings.app_count = apps.size();
    settings.hold_seconds = s.settings.hold;
    settings.buffer = s.settings.buffer.step;
    settings.buffer_frames = s.settings.buffer.frames;
    settings.margin_frames = s.settings.margin;
    settings.rendering = s.settings.rendering;
    settings.hrtf = s.settings.hrtf.c_str();
    settings.room = s.settings.values.room;
    settings.front_angle = s.settings.values.front_angle;
    settings.side_angle = s.settings.values.side_angle;
    settings.rear_angle = s.settings.values.rear_angle;
    vspk_control_state state{};
    state.size = sizeof state;
    state.version = s.version.c_str();
    state.settings = &settings;
    state.status = s.status ? &*s.status : nullptr;
    state.rendering_used = s.rendering_used;
    state.error = s.error.empty() ? nullptr : s.error.c_str();
    state.error_time = s.error_time;
    state.hrtfs = hrtfs.data();
    state.hrtf_count = hrtfs.size();
    state.speaker_setup = s.speaker_setup;
    take(&state);
}
template <typename Take>
void with_c_outputs(const std::vector<OutputInfo> &outputs, Take take) {
    std::vector<vspk_output> all;
    for (const OutputInfo &o : outputs)
        all.push_back({o.uid.c_str(), o.name.c_str(), o.rate, o.rates.data(), o.rates.size(),
                       o.has_input});
    take(all.data(), all.size());
}

}  // namespace vspk
