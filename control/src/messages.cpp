// SPDX-License-Identifier: BSL-1.0
#include "messages.h"

#include <cfloat>
#include <cmath>
#include <cstring>

namespace vspk {
namespace {

XpcRef new_dictionary() { return XpcRef::take(xpc_dictionary_create(nullptr, nullptr, 0)); }

// ---- Reading. Each returns false if the value is not there, or is not what it must be.

bool is(xpc_object_t object, xpc_type_t type) { return object && xpc_get_type(object) == type; }

bool read(xpc_object_t from, std::size_t most, std::string *out) {
    if (!is(from, XPC_TYPE_STRING) || xpc_string_get_length(from) > most) return false;
    out->assign(xpc_string_get_string_ptr(from), xpc_string_get_length(from));
    return out->find('\0') == std::string::npos && valid_utf8(*out);
}
bool read(xpc_object_t from, bool *out) {
    if (!is(from, XPC_TYPE_BOOL)) return false;
    *out = xpc_bool_get_value(from);
    return true;
}
bool read(xpc_object_t from, double *out) {
    if (!is(from, XPC_TYPE_DOUBLE)) return false;
    *out = xpc_double_get_value(from);
    return true;
}
bool read(xpc_object_t from, std::int64_t *out) {
    if (!is(from, XPC_TYPE_INT64)) return false;
    *out = xpc_int64_get_value(from);
    return true;
}
bool read(xpc_object_t from, std::uint64_t *out) {
    if (!is(from, XPC_TYPE_UINT64)) return false;
    *out = xpc_uint64_get_value(from);
    return true;
}
bool read(xpc_object_t from, std::uint32_t *out) {
    std::uint64_t value = 0;
    if (!read(from, &value) || value > UINT32_MAX) return false;
    *out = static_cast<std::uint32_t>(value);
    return true;
}
// An enumeration with the values 0 to last.
template <typename Enum>
bool read(xpc_object_t from, Enum last, Enum *out) {
    std::int64_t value = 0;
    if (!read(from, &value) || value < 0 || value > static_cast<std::int64_t>(last)) return false;
    *out = static_cast<Enum>(value);
    return true;
}
template <typename Item, typename Read>
bool read_list(xpc_object_t from, std::size_t most, std::vector<Item> *out, Read read_item) {
    if (!is(from, XPC_TYPE_ARRAY) || xpc_array_get_count(from) > most) return false;
    out->clear();
    for (std::size_t i = 0; i < xpc_array_get_count(from); i++) {
        Item item{};
        if (!read_item(xpc_array_get_value(from, i), &item)) return false;
        out->push_back(std::move(item));
    }
    return true;
}
bool read_apps(xpc_object_t from, std::vector<std::string> *out) {
    return read_list(from, kMaxApps, out, [](xpc_object_t item, std::string *app) {
        return read(item, kMaxBundleId, app);
    }) && valid_apps(*out);
}

xpc_object_t at(xpc_object_t dictionary, const char *key) {
    return xpc_dictionary_get_value(dictionary, key);
}

// ---- Writing

template <typename Items, typename Make>
void set_list(xpc_object_t to, const char *key, const Items &items, Make make) {
    const XpcRef list = XpcRef::take(xpc_array_create(nullptr, 0));
    for (const auto &item : items) xpc_array_append_value(list.get(), make(item).get());
    xpc_dictionary_set_value(to, key, list.get());
}
void set_apps(xpc_object_t to, const std::vector<std::string> &apps) {
    set_list(to, "apps", apps, [](const std::string &app) {
        return XpcRef::take(xpc_string_create(app.c_str()));
    });
}

void set_buffer(xpc_object_t to, const Buffer &buffer) {
    if (buffer.step == VSPK_BUFFER_FRAMES) xpc_dictionary_set_int64(to, "buffer", buffer.frames);
    else xpc_dictionary_set_string(to, "buffer", buffer_step_name(buffer.step).c_str());
}
bool read(xpc_object_t from, Buffer *out) {
    std::int64_t frames = 0;
    std::string name;
    if (read(from, &frames)) {
        if (!valid_buffer(frames)) return false;
        *out = {VSPK_BUFFER_FRAMES, static_cast<std::uint32_t>(frames)};
        return true;
    }
    if (!read(from, kMaxText, &name)) return false;
    const std::optional<vspk_buffer> step = buffer_step(name);
    if (step) *out = {*step, 0};
    return step.has_value();
}

// ---- The router's status. Everything but the size, by name; one list for both directions.

struct Writer {
    xpc_object_t to;
    bool operator()(const char *key, bool &v) { return xpc_dictionary_set_bool(to, key, v), true; }
    bool operator()(const char *key, double &v) {
        return xpc_dictionary_set_double(to, key, v), true;
    }
    bool operator()(const char *key, std::uint32_t &v) {
        return xpc_dictionary_set_uint64(to, key, v), true;
    }
    bool operator()(const char *key, std::uint64_t &v) {
        return xpc_dictionary_set_uint64(to, key, v), true;
    }
    bool operator()(const char *key, std::int64_t &v) {
        return xpc_dictionary_set_int64(to, key, v), true;
    }
    template <typename Enum>
    bool operator()(const char *key, Enum &v, Enum) {
        return xpc_dictionary_set_int64(to, key, v), true;
    }
};
struct Reader {
    xpc_object_t from;
    template <typename T>
    bool operator()(const char *key, T &v) {
        return read(at(from, key), &v);
    }
    template <typename Enum>
    bool operator()(const char *key, Enum &v, Enum last) {
        return read(at(from, key), last, &v);
    }
};
template <typename Visitor>
bool visit(vspk_status &s, Visitor each) {
    return each("state", s.state, VSPK_STATE_BUSY) && each("mode", s.mode, VSPK_MODE_APPS) &&
           each("attached", s.attached) && each("playing", s.playing) &&
           each("seconds", s.seconds) && each("rate", s.sample_rate) &&
           each("buffer", s.buffer_frames) && each("target", s.target_latency_frames) &&
           each("reported", s.reported_latency_frames) && each("latency", s.latency_frames) &&
           each("offset", s.offset_ppm) && each("correction", s.correction_ppm) &&
           each("offset-source", s.offset_source, VSPK_OFFSET_MEASURED) &&
           each("callbacks", s.callbacks) && each("start", s.start_number) &&
           each("placements", s.placements) && each("spare", s.spare_frames) &&
           each("late", s.late_frames) && each("lost", s.lost_frames) &&
           each("missed", s.missed_frames) && each("skipped", s.skipped_frames) &&
           each("clipped", s.clipped_samples) && each("restarts", s.output_restarts) &&
           each("recording-lost", s.recording_lost_frames) && each("ahead", s.least_ahead_frames) &&
           each("low-latency", s.step_latency_frames[0]) && each("standard", s.step_latency_frames[1]) &&
           each("stable", s.step_latency_frames[2]);
}

// ---- What belongs to an HRTF, in a dictionary with other things

void set_values(xpc_object_t to, const HrtfValues &v) {
    xpc_dictionary_set_double(to, "room", v.room);
    xpc_dictionary_set_double(to, "front-angle", v.front_angle);
    xpc_dictionary_set_double(to, "side-angle", v.side_angle);
    xpc_dictionary_set_double(to, "rear-angle", v.rear_angle);
}
bool read_values(xpc_object_t from, HrtfValues *v) {
    return read(at(from, "room"), &v->room) && valid_room(v->room) &&
           read(at(from, "front-angle"), &v->front_angle) && valid_front_angle(v->front_angle) &&
           read(at(from, "side-angle"), &v->side_angle) && valid_side_angle(v->side_angle) &&
           read(at(from, "rear-angle"), &v->rear_angle) && valid_rear_angle(v->rear_angle);
}

XpcRef encode(const Settings &s) {
    const XpcRef to = new_dictionary();
    xpc_dictionary_set_string(to.get(), "output", s.output.c_str());
    xpc_dictionary_set_string(to.get(), "output-name", s.output_name.c_str());
    xpc_dictionary_set_int64(to.get(), "mode", s.mode);
    set_apps(to.get(), s.apps);
    xpc_dictionary_set_double(to.get(), "hold", s.hold);
    set_buffer(to.get(), s.buffer);
    xpc_dictionary_set_int64(to.get(), "margin", s.margin);
    xpc_dictionary_set_int64(to.get(), "rendering", s.rendering);
    xpc_dictionary_set_string(to.get(), "hrtf", s.hrtf.c_str());
    set_values(to.get(), s.values);
    return to;
}

}  // namespace

// ---- What is valid

bool valid_utf8(const std::string &text) {
    // XPC and the C API pass bytes; everything else needs real text.
    for (std::size_t i = 0; i < text.size();) {
        const auto lead = static_cast<unsigned char>(text[i]);
        const std::size_t length = lead < 0x80 ? 1 : lead >= 0xC2 && lead < 0xE0 ? 2
                                   : lead >= 0xE0 && lead < 0xF0                 ? 3
                                   : lead >= 0xF0 && lead < 0xF5                 ? 4
                                                                                 : 0;
        if (length == 0 || i + length > text.size()) return false;
        std::uint32_t code = length == 1 ? lead : lead & (0xFFu >> (length + 1));
        for (std::size_t k = 1; k < length; k++) {
            const auto next = static_cast<unsigned char>(text[i + k]);
            if ((next & 0xC0) != 0x80) return false;
            code = code << 6 | (next & 0x3Fu);
        }
        if ((length == 3 && code < 0x800) || (length == 4 && (code < 0x10000 || code > 0x10FFFF)) ||
            (code >= 0xD800 && code < 0xE000))
            return false;
        i += length;
    }
    return true;
}
bool valid_output(const std::string &uid) {
    return !uid.empty() && uid.size() <= kMaxUid && valid_utf8(uid);
}
bool valid_mode(std::int64_t mode) { return mode >= VSPK_MODE_ALWAYS && mode <= VSPK_MODE_APPS; }
bool valid_apps(const std::vector<std::string> &apps) {
    if (apps.size() > kMaxApps) return false;
    for (const std::string &app : apps)
        if (app.empty() || app.size() > kMaxBundleId || !valid_utf8(app)) return false;
    return true;
}
bool valid_hold(double seconds) { return seconds >= 0 && seconds <= kMaxHold; }
bool valid_buffer(std::int64_t frames) {
    return frames >= kMinBuffer && frames <= kMaxFramesSetting;
}
std::string buffer_step_name(vspk_buffer step) {
    switch (step) {
    case VSPK_BUFFER_LOW_LATENCY: return "low-latency";
    case VSPK_BUFFER_STANDARD: return "standard";
    case VSPK_BUFFER_STABLE: return "stable";
    case VSPK_BUFFER_FRAMES: break;
    }
    return {};
}
std::optional<vspk_buffer> buffer_step(const std::string &name) {
    for (const vspk_buffer step : {VSPK_BUFFER_LOW_LATENCY, VSPK_BUFFER_STANDARD, VSPK_BUFFER_STABLE})
        if (name == buffer_step_name(step)) return step;
    return std::nullopt;
}
bool valid_margin(std::int64_t frames) { return frames >= 0 && frames <= kMaxFramesSetting; }
bool valid_rendering(std::int64_t rendering) {
    return rendering == VSPK_RENDERING_BINAURAL || rendering == VSPK_RENDERING_DOWNMIX;
}
bool valid_hrtf(const std::string &name) {
    if (name.size() > kMaxHrtfName || (!name.empty() && name[0] == '.') || !valid_utf8(name))
        return false;
    for (const char c : name)
        if (c == '/' || c == ':' || static_cast<unsigned char>(c) < 0x20 || c == 0x7F) return false;
    return true;
}
bool valid_room(double amount) { return amount >= 0 && amount <= 1; }
bool valid_front_angle(double degrees) {
    return degrees >= VSPK_FRONT_ANGLE_MIN && degrees <= VSPK_FRONT_ANGLE_MAX;
}
bool valid_side_angle(double degrees) {
    return degrees >= VSPK_SIDE_ANGLE_MIN && degrees <= VSPK_SIDE_ANGLE_MAX;
}
bool valid_rear_angle(double degrees) {
    return degrees >= VSPK_REAR_ANGLE_MIN && degrees <= VSPK_REAR_ANGLE_MAX;
}

// ---- The values of the HRTFs

HrtfValues Settings::values_of(const std::string &name) const {
    if (name == hrtf) return values;
    const auto found = others.find(name);
    return found == others.end() ? HrtfValues() : found->second;
}
void Settings::set_values_of(const std::string &name, const HrtfValues &v) {
    if (name == hrtf) values = v;
    else others[name] = v;
}
void Settings::choose_hrtf(const std::string &name) {
    if (name == hrtf) return;
    const HrtfValues next = values_of(name);
    others[hrtf] = values;
    others.erase(name);
    hrtf = name;
    values = next;
}

// ---- Changes

void Changes::apply(Settings *s) const {
    if (output) s->output = *output;
    if (mode) s->mode = *mode;
    if (apps) s->apps = *apps;
    if (hold) s->hold = *hold;
    if (buffer) s->buffer = *buffer;
    if (margin) s->margin = *margin;
    if (rendering) s->rendering = *rendering;
    if (hrtf) s->choose_hrtf(*hrtf);
    if (!room && !front_angle && !side_angle && !rear_angle) return;
    const std::string &of = of_hrtf ? *of_hrtf : s->hrtf;
    HrtfValues values = s->values_of(of);
    if (room) values.room = *room;
    if (front_angle) values.front_angle = *front_angle;
    if (side_angle) values.side_angle = *side_angle;
    if (rear_angle) values.rear_angle = *rear_angle;
    s->set_values_of(of, values);
}

XpcRef encode(const Changes &c) {
    const XpcRef to = new_dictionary();
    if (c.output) xpc_dictionary_set_string(to.get(), "output", c.output->c_str());
    if (c.mode) xpc_dictionary_set_int64(to.get(), "mode", *c.mode);
    if (c.apps) set_apps(to.get(), *c.apps);
    if (c.hold) xpc_dictionary_set_double(to.get(), "hold", *c.hold);
    if (c.buffer) set_buffer(to.get(), *c.buffer);
    if (c.margin) xpc_dictionary_set_int64(to.get(), "margin", *c.margin);
    if (c.rendering) xpc_dictionary_set_int64(to.get(), "rendering", *c.rendering);
    if (c.hrtf) xpc_dictionary_set_string(to.get(), "hrtf", c.hrtf->c_str());
    if (c.of_hrtf) xpc_dictionary_set_string(to.get(), "of-hrtf", c.of_hrtf->c_str());
    if (c.room) xpc_dictionary_set_double(to.get(), "room", *c.room);
    if (c.front_angle) xpc_dictionary_set_double(to.get(), "front-angle", *c.front_angle);
    if (c.side_angle) xpc_dictionary_set_double(to.get(), "side-angle", *c.side_angle);
    if (c.rear_angle) xpc_dictionary_set_double(to.get(), "rear-angle", *c.rear_angle);
    return to;
}

bool decode(xpc_object_t from, Changes *out, std::string *why) {
    *out = Changes();
    if (!is(from, XPC_TYPE_DICTIONARY)) {
        *why = "no changes";
        return false;
    }
    // Without blocks that throw: apply() is C code.
    __block bool good = true;
    xpc_dictionary_apply(from, ^bool(const char *key, xpc_object_t value) {
      const std::string name = key;
      std::string text;
      std::int64_t number = 0;
      double real = 0;
      if (name == "output") {
          if ((good = read(value, kMaxUid, &text))) out->output = text;
      } else if (name == "mode") {
          if ((good = read(value, &number) && valid_mode(number)))
              out->mode = static_cast<vspk_mode>(number);
      } else if (name == "apps") {
          std::vector<std::string> apps;
          if ((good = read_apps(value, &apps))) out->apps = std::move(apps);
      } else if (name == "hold") {
          if ((good = read(value, &real) && valid_hold(real))) out->hold = real;
      } else if (name == "buffer") {
          Buffer buffer;
          if ((good = read(value, &buffer))) out->buffer = buffer;
      } else if (name == "margin") {
          if ((good = read(value, &number) && valid_margin(number)))
              out->margin = static_cast<std::uint32_t>(number);
      } else if (name == "rendering") {
          if ((good = read(value, &number) && valid_rendering(number)))
              out->rendering = static_cast<vspk_rendering>(number);
      } else if (name == "hrtf") {
          if ((good = read(value, kMaxHrtfName, &text) && valid_hrtf(text))) out->hrtf = text;
      } else if (name == "of-hrtf") {
          if ((good = read(value, kMaxHrtfName, &text) && valid_hrtf(text))) out->of_hrtf = text;
      } else if (name == "room") {
          if ((good = read(value, &real) && valid_room(real))) out->room = real;
      } else if (name == "front-angle") {
          if ((good = read(value, &real) && valid_front_angle(real))) out->front_angle = real;
      } else if (name == "side-angle") {
          if ((good = read(value, &real) && valid_side_angle(real))) out->side_angle = real;
      } else if (name == "rear-angle") {
          if ((good = read(value, &real) && valid_rear_angle(real))) out->rear_angle = real;
      } else {
          *why = "there is no such setting";
          good = false;
          return false;
      }
      if (!good) *why = "not a valid value for the setting " + name;
      return good;
    });
    if (good && out->hrtf && out->of_hrtf) {
        *why = "an HRTF is chosen in the same change as values are set for a certain one";
        return false;
    }
    return good;
}

// ---- State

XpcRef encode(const State &s) {
    const XpcRef to = new_dictionary();
    xpc_dictionary_set_string(to.get(), "daemon", s.version.c_str());
    xpc_dictionary_set_value(to.get(), "settings", encode(s.settings).get());
    if (s.status) {
        const XpcRef status = new_dictionary();
        vspk_status copy = *s.status;
        (void)visit(copy, Writer{status.get()});
        xpc_dictionary_set_value(to.get(), "status", status.get());
    }
    xpc_dictionary_set_int64(to.get(), "rendering-used", s.rendering_used);
    xpc_dictionary_set_string(to.get(), "error", s.error.c_str());
    xpc_dictionary_set_double(to.get(), "error-time", s.error_time);
    set_list(to.get(), "hrtfs", s.hrtfs, [](const HrtfInfo &h) {
        const XpcRef item = new_dictionary();
        xpc_dictionary_set_string(item.get(), "name", h.name.c_str());
        xpc_dictionary_set_bool(item.get(), "shipped", h.shipped);
        set_values(item.get(), h.values);
        return item;
    });
    xpc_dictionary_set_int64(to.get(), "speaker-setup", s.speaker_setup);
    return to;
}

bool decode(xpc_object_t from, State *out) {
    if (!is(from, XPC_TYPE_DICTIONARY)) return false;
    xpc_object_t const settings = at(from, "settings");
    if (!is(settings, XPC_TYPE_DICTIONARY)) return false;
    Settings &s = out->settings;
    std::int64_t margin = 0;
    const bool good =
        read(at(settings, "output"), kMaxUid, &s.output) &&
        read(at(settings, "output-name"), kMaxText, &s.output_name) &&
        read(at(settings, "mode"), VSPK_MODE_APPS, &s.mode) &&
        read_apps(at(settings, "apps"), &s.apps) && read(at(settings, "hold"), &s.hold) &&
        valid_hold(s.hold) && read(at(settings, "buffer"), &s.buffer) &&
        read(at(settings, "margin"), &margin) && valid_margin(margin) &&
        read(at(settings, "rendering"), VSPK_RENDERING_DOWNMIX, &s.rendering) &&
        read(at(settings, "hrtf"), kMaxHrtfName, &s.hrtf) && valid_hrtf(s.hrtf) &&
        read_values(settings, &s.values);
    if (!good) return false;
    s.margin = static_cast<std::uint32_t>(margin);

    out->status.reset();
    if (xpc_object_t const status = at(from, "status")) {
        out->status.emplace();
        out->status->size = sizeof(vspk_status);
        if (!is(status, XPC_TYPE_DICTIONARY) || !visit(*out->status, Reader{status})) return false;
    }
    return read(at(from, "daemon"), kMaxText, &out->version) &&
           read(at(from, "rendering-used"), VSPK_RENDERING_DOWNMIX, &out->rendering_used) &&
           read(at(from, "speaker-setup"), VSPK_SPEAKERS_OTHER, &out->speaker_setup) &&
           read(at(from, "error"), kMaxText, &out->error) &&
           read(at(from, "error-time"), &out->error_time) &&
           read_list(at(from, "hrtfs"), kMaxList, &out->hrtfs, [](xpc_object_t item, HrtfInfo *h) {
               return is(item, XPC_TYPE_DICTIONARY) &&
                      read(at(item, "name"), kMaxHrtfName, &h->name) &&
                      read(at(item, "shipped"), &h->shipped) && read_values(item, &h->values);
           });
}

// ---- Outputs and levels

XpcRef encode(const std::vector<OutputInfo> &outputs) {
    const XpcRef list = XpcRef::take(xpc_array_create(nullptr, 0));
    for (const OutputInfo &o : outputs) {
        const XpcRef item = new_dictionary();
        xpc_dictionary_set_string(item.get(), "uid", o.uid.c_str());
        xpc_dictionary_set_string(item.get(), "name", o.name.c_str());
        xpc_dictionary_set_uint64(item.get(), "rate", o.rate);
        xpc_dictionary_set_bool(item.get(), "has-input", o.has_input);
        set_list(item.get(), "rates", o.rates,
                 [](std::uint32_t rate) { return XpcRef::take(xpc_uint64_create(rate)); });
        xpc_array_append_value(list.get(), item.get());
    }
    return list;
}

bool decode(xpc_object_t from, std::vector<OutputInfo> *out) {
    return read_list(from, kMaxList, out, [](xpc_object_t item, OutputInfo *o) {
        return is(item, XPC_TYPE_DICTIONARY) && read(at(item, "uid"), kMaxUid, &o->uid) &&
               read(at(item, "name"), kMaxText, &o->name) && read(at(item, "rate"), &o->rate) &&
               read(at(item, "has-input"), &o->has_input) &&
               read_list(at(item, "rates"), kMaxList, &o->rates,
                         [](xpc_object_t rate, std::uint32_t *r) { return read(rate, r); });
    });
}

XpcRef encode(const vspk_levels &levels) {
    float all[10];
    static_assert(sizeof levels.input + sizeof levels.output == sizeof all);
    std::memcpy(all, levels.input, sizeof levels.input);
    std::memcpy(all + 8, levels.output, sizeof levels.output);
    return XpcRef::take(xpc_data_create(all, sizeof all));
}

bool decode(xpc_object_t from, vspk_levels *out) {
    float all[10];
    if (!is(from, XPC_TYPE_DATA) || xpc_data_get_length(from) != sizeof all) return false;
    std::memcpy(all, xpc_data_get_bytes_ptr(from), sizeof all);
    for (const float level : all)
        if (!(level >= 0 && level <= FLT_MAX)) return false;
    *out = {};
    out->size = sizeof *out;
    std::memcpy(out->input, all, sizeof out->input);
    std::memcpy(out->output, all + 8, sizeof out->output);
    return true;
}

std::optional<std::string> string_entry(xpc_object_t dictionary, const char *key,
                                        std::size_t most) {
    std::string text;
    if (!read(at(dictionary, key), most, &text)) return std::nullopt;
    return text;
}

}  // namespace vspk
