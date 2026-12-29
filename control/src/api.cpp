// SPDX-License-Identifier: BSL-1.0
//
// The C API of the client: checks the arguments and keeps exceptions from crossing the boundary.
#include <algorithm>
#include <cstring>
#include <new>
#include <string>
#include <utility>

#include "handle.h"
#include "messages.h"

namespace {

using vspk::XpcRef;

template <typename Function>
vspk_result guarded(Function function) noexcept {
    try {
        return function();
    } catch (...) {
        return VSPK_ERROR_NO_DAEMON;  // out of memory
    }
}

// Takes the caller's version of a struct; a larger one comes from a newer header.
template <typename T>
bool copy_in(const T *from, T *to) {
    if (!from || from->size < sizeof from->size || from->size > sizeof *to) return false;
    std::memcpy(to, from, from->size);
    to->size = sizeof *to;
    return true;
}

void explain(const std::string &text, char *why, std::size_t size) {
    if (!why || size == 0) return;
    std::size_t length = std::min(text.size(), size - 1);
    // Not in the middle of a character.
    while (length > 0 && length < text.size() && (text[length] & 0xC0) == 0x80) length--;
    std::memcpy(why, text.data(), length);
    why[length] = 0;
}

vspk_result fail(vspk_result result, const std::string &text, char *why, std::size_t size) {
    explain(text, why, size);
    return result;
}

// False with *why if a pointer is missing.
bool changes_from(const vspk_settings &s, std::uint32_t which, vspk::Changes *c, std::string *why) {
    constexpr std::uint32_t kAll = (VSPK_SETTING_OF_HRTF << 1) - 1;
    if (which & ~kAll) return *why = "there is no such setting", false;
    if (which & VSPK_SETTING_OUTPUT) c->output = s.output ? s.output : "";
    if (which & VSPK_SETTING_MODE) c->mode = s.mode;
    if (which & VSPK_SETTING_APPS) {
        if (s.app_count > 0 && !s.apps) return *why = "the list of apps is missing", false;
        if (s.app_count > vspk::kMaxApps) return *why = "too many apps", false;
        c->apps.emplace();
        for (std::size_t i = 0; i < s.app_count; i++) {
            if (!s.apps[i]) return *why = "the name of an app is missing", false;
            c->apps->push_back(s.apps[i]);
        }
    }
    if (which & VSPK_SETTING_HOLD) c->hold = s.hold_seconds;
    if (which & VSPK_SETTING_BUFFER) {
        if (s.buffer != VSPK_BUFFER_FRAMES && vspk::buffer_step_name(s.buffer).empty())
            return *why = "there is no such step of the buffer", false;
        if (s.buffer != VSPK_BUFFER_FRAMES) c->buffer = vspk::Buffer{s.buffer, 0};
        else if (s.buffer_frames == 0) c->buffer = vspk::Buffer();
        else c->buffer = vspk::Buffer{VSPK_BUFFER_FRAMES, s.buffer_frames};
    }
    if (which & VSPK_SETTING_MARGIN) c->margin = s.margin_frames;
    if (which & VSPK_SETTING_RENDERING) c->rendering = s.rendering;
    if (which & VSPK_SETTING_HRTF) c->hrtf = s.hrtf ? s.hrtf : "";
    if (which & VSPK_SETTING_OF_HRTF) c->of_hrtf = s.hrtf ? s.hrtf : "";
    if (which & VSPK_SETTING_ROOM) c->room = s.room;
    if (which & VSPK_SETTING_FRONT_ANGLE) c->front_angle = s.front_angle;
    if (which & VSPK_SETTING_SIDE_ANGLE) c->side_angle = s.side_angle;
    if (which & VSPK_SETTING_REAR_ANGLE) c->rear_angle = s.rear_angle;
    return true;
}

vspk_result with_name(vspk_control *control, const char *request, const char *name, int file,
                      char *why, std::size_t why_size) {
    explain("", why, why_size);
    if (!control || !name || !*name || !vspk::valid_hrtf(name))
        return fail(VSPK_ERROR_ARGUMENT, "not a valid name", why, why_size);
    return guarded([&] {
        XpcRef descriptor;
        if (file >= 0) descriptor = XpcRef::take(xpc_fd_create(file));
        std::string text;
        const vspk_result result = control->client->call(
            request,
            [&](xpc_object_t message) {
                xpc_dictionary_set_string(message, vspk::key::kName, name);
                if (descriptor) xpc_dictionary_set_value(message, vspk::key::kFile, descriptor.get());
            },
            nullptr, &text);
        return fail(result, text, why, why_size);
    });
}

}  // namespace

vspk_result vspk::open_control(Client::Connect connect, const vspk_control_callbacks *callbacks,
                               vspk_control **out) {
    if (!out) return VSPK_ERROR_ARGUMENT;
    *out = nullptr;
    vspk_control_callbacks c{};
    if (callbacks && !copy_in(callbacks, &c)) return VSPK_ERROR_ARGUMENT;
    return guarded([&] {
        auto client = std::make_shared<Client>(std::move(connect), c, callbacks != nullptr);
        *out = new vspk_control{client};
        client->start();
        return VSPK_OK;
    });
}

vspk_result vspk_control_open(const vspk_control_callbacks *callbacks, vspk_control **out) {
    return vspk::open_control(
        [](dispatch_queue_t queue) {
            return XpcRef::take(
                xpc_connection_create_mach_service(vspk::kDaemonService, queue, 0));
        },
        callbacks, out);
}

void vspk_control_close(vspk_control *control) {
    if (!control) return;
    control->client->close();
    delete control;
}

void vspk_control_want_levels(vspk_control *control, bool wanted) {
    if (control) control->client->want_levels(wanted);
}

vspk_result vspk_control_get_state(vspk_control *control,
                                   void (*callback)(void *, const vspk_control_state *),
                                   void *context) {
    if (!control || !callback) return VSPK_ERROR_ARGUMENT;
    XpcRef reply;
    vspk::State state;
    const vspk_result result = guarded([&] {
        const vspk_result called =
            control->client->call(vspk::kRequestState, nullptr, &reply, nullptr);
        if (called != VSPK_OK) return called;
        return vspk::decode(xpc_dictionary_get_value(reply.get(), vspk::key::kState), &state)
                   ? VSPK_OK
                   : VSPK_ERROR_NO_DAEMON;
    });
    if (result != VSPK_OK) return result;
    vspk::with_c_state(state, [&](const vspk_control_state *s) { callback(context, s); });
    return VSPK_OK;
}

vspk_result vspk_control_get_outputs(vspk_control *control,
                                     void (*callback)(void *, const vspk_output *, size_t),
                                     void *context) {
    if (!control || !callback) return VSPK_ERROR_ARGUMENT;
    XpcRef reply;
    std::vector<vspk::OutputInfo> outputs;
    const vspk_result result = guarded([&] {
        const vspk_result called =
            control->client->call(vspk::kRequestOutputs, nullptr, &reply, nullptr);
        if (called != VSPK_OK) return called;
        return vspk::decode(xpc_dictionary_get_value(reply.get(), vspk::key::kOutputs), &outputs)
                   ? VSPK_OK
                   : VSPK_ERROR_NO_DAEMON;
    });
    if (result != VSPK_OK) return result;
    vspk::with_c_outputs(outputs, [&](const vspk_output *o, std::size_t count) {
        callback(context, o, count);
    });
    return VSPK_OK;
}

vspk_result vspk_control_set(vspk_control *control, const vspk_settings *settings, uint32_t which,
                             char *why, size_t why_size) {
    explain("", why, why_size);
    vspk_settings s{};
    if (!control || !copy_in(settings, &s))
        return fail(VSPK_ERROR_ARGUMENT, "invalid argument", why, why_size);
    return guarded([&] {
        std::string text;
        vspk::Changes changes, checked;
        if (!changes_from(s, which, &changes, &text))
            return fail(VSPK_ERROR_ARGUMENT, text, why, why_size);
        // The daemon checks it again in the same way.
        const XpcRef message = vspk::encode(changes);
        if (!vspk::decode(message.get(), &checked, &text))
            return fail(VSPK_ERROR_ARGUMENT, text, why, why_size);
        const vspk_result result = control->client->call(
            vspk::kRequestSet,
            [&](xpc_object_t to) {
                xpc_dictionary_set_value(to, vspk::key::kChanges, message.get());
            },
            nullptr, &text);
        return fail(result, text, why, why_size);
    });
}

vspk_result vspk_control_import_hrtf(vspk_control *control, const char *name, int file, char *why,
                                     size_t why_size) {
    if (file < 0) return fail(VSPK_ERROR_ARGUMENT, "no file", why, why_size);
    return with_name(control, vspk::kRequestImport, name, file, why, why_size);
}

vspk_result vspk_control_delete_hrtf(vspk_control *control, const char *name, char *why,
                                     size_t why_size) {
    return with_name(control, vspk::kRequestDelete, name, -1, why, why_size);
}

vspk_result vspk_control_reset_speaker_setup(vspk_control *control, char *why, size_t why_size) {
    explain("", why, why_size);
    if (!control) return fail(VSPK_ERROR_ARGUMENT, "invalid argument", why, why_size);
    return guarded([&] {
        std::string text;
        const vspk_result result =
            control->client->call(vspk::kRequestResetSetup, nullptr, nullptr, &text);
        return fail(result, text, why, why_size);
    });
}

const char *vspk_speaker_setup_name(vspk_speaker_setup setup) {
    switch (setup) {
    case VSPK_SPEAKERS_UNKNOWN: break;
    case VSPK_SPEAKERS_7_1_REAR: return "7.1 Rear Surround";
    case VSPK_SPEAKERS_5_1: return "5.1 Surround";
    case VSPK_SPEAKERS_STEREO: return "Stereo";
    case VSPK_SPEAKERS_QUADRAPHONIC: return "Quadraphonic";
    case VSPK_SPEAKERS_6_1: return "6.1 Surround";
    case VSPK_SPEAKERS_7_1: return "7.1 Surround";
    case VSPK_SPEAKERS_HEXAGONAL: return "Hexagonal";
    case VSPK_SPEAKERS_OCTAGONAL: return "Octagonal";
    case VSPK_SPEAKERS_OTHER: return "other";
    }
    return nullptr;
}
