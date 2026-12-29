// SPDX-License-Identifier: BSL-1.0
//
// What the daemon and its clients send each other survives the way, and nothing else gets through.
#include "messages.h"

#include <cmath>
#include <functional>
#include <limits>
#include <random>

#include "check.h"

using namespace vspk;

namespace {

State example() {
    State s;
    s.version = "1.2.3";
    s.settings = {"uid \xC3\xA9", "Name", VSPK_MODE_APPS, {"com.example.a", "b"}, 2.5, {VSPK_BUFFER_FRAMES, 128}, 0,
                  VSPK_RENDERING_DOWNMIX, "Mine", {0.25, 22, 60, 170.5}, {}};
    vspk_status status{};
    status.size = sizeof status;
    status.state = VSPK_STATE_BUSY;
    status.mode = VSPK_MODE_APPS;
    status.attached = true;
    status.seconds = 12.5;
    status.sample_rate = 44100;
    status.latency_frames = std::nan("");
    status.offset_ppm = -3.25;
    status.offset_source = VSPK_OFFSET_SAVED;
    status.lost_frames = std::numeric_limits<std::uint64_t>::max();
    status.spare_frames = -7;
    status.least_ahead_frames = std::numeric_limits<std::int64_t>::max();
    status.step_latency_frames[0] = 1018;
    status.step_latency_frames[2] = 2554;
    s.status = status;
    s.rendering_used = VSPK_RENDERING_DOWNMIX;
    s.error = "why";
    s.error_time = 1e9;
    s.speaker_setup = VSPK_SPEAKERS_OCTAGONAL;
    s.hrtfs = {{"One", true, {1, 5, 120, 120}}, {"Mine", false, s.settings.values}};
    return s;
}

void test_state() {
    const State s = example();
    State back;
    CHECK(decode(encode(s).get(), &back));
    CHECK(back.version == s.version && back.settings == s.settings);
    CHECK(back.status && back.status->size == sizeof(vspk_status));
    CHECK(back.status->state == VSPK_STATE_BUSY && back.status->mode == VSPK_MODE_APPS);
    CHECK(back.status->attached && !back.status->playing && back.status->seconds == 12.5);
    CHECK(back.status->sample_rate == 44100 && std::isnan(back.status->latency_frames));
    CHECK(back.status->offset_ppm == -3.25 && back.status->offset_source == VSPK_OFFSET_SAVED);
    CHECK(back.status->lost_frames == s.status->lost_frames && back.status->spare_frames == -7);
    CHECK(back.status->least_ahead_frames == s.status->least_ahead_frames);
    CHECK(back.status->step_latency_frames[0] == 1018 && back.status->step_latency_frames[1] == 0);
    CHECK(back.status->step_latency_frames[2] == 2554);
    CHECK(back.error == "why" && back.error_time == 1e9);
    CHECK(back.speaker_setup == VSPK_SPEAKERS_OCTAGONAL);
    CHECK(back.hrtfs.size() == 2 && back.hrtfs[0].shipped && back.hrtfs[1].name == "Mine");
    CHECK(back.hrtfs[0].values == s.hrtfs[0].values && back.hrtfs[1].values == s.settings.values);
    bool taken = false;
    with_c_state(back, [&](const vspk_control_state *c) {
        taken = true;
        CHECK(c->settings->app_count == 2 && std::string(c->settings->apps[1]) == "b");
        CHECK(c->settings->buffer == VSPK_BUFFER_FRAMES && c->settings->buffer_frames == 128);
        CHECK(c->settings->front_angle == 22 && c->settings->side_angle == 60);
        CHECK(c->settings->rear_angle == 170.5);
        CHECK(c->hrtfs[0].room == 1 && c->hrtfs[0].front_angle == 5);
        CHECK(c->hrtfs[0].side_angle == 120 && c->hrtfs[1].rear_angle == 170.5);
        CHECK(c->speaker_setup == VSPK_SPEAKERS_OCTAGONAL);
        CHECK(c->status->sample_rate == 44100 && std::string(c->error) == "why");
    });
    CHECK(taken);
    for (const auto &spoil : {+[](HrtfValues *v) { v->room = 1.1; }, +[](HrtfValues *v) { v->front_angle = 61; },
                              +[](HrtfValues *v) { v->side_angle = std::nan(""); },
                              +[](HrtfValues *v) { v->rear_angle = 0; }}) {
        State bad = s;
        spoil(&bad.hrtfs[1].values);
        CHECK(!decode(encode(bad).get(), &back));
        bad = s;
        spoil(&bad.settings.values);
        CHECK(!decode(encode(bad).get(), &back));
    }

    for (const int setup : {-1, VSPK_SPEAKERS_OTHER + 1}) {
        const XpcRef message = encode(s);
        xpc_dictionary_set_int64(message.get(), "speaker-setup", setup);
        CHECK(!decode(message.get(), &back));
    }

    State empty;
    CHECK(decode(encode(empty).get(), &back) && !back.status && back.speaker_setup == VSPK_SPEAKERS_UNKNOWN);
    with_c_state(back, [&](const vspk_control_state *c) {
        CHECK(!c->settings->output && !c->settings->output_name && !c->status && !c->error);
        CHECK(c->settings->buffer == VSPK_BUFFER_STANDARD && c->settings->buffer_frames == 0);
    });
}

void test_lists() {
    const std::vector<OutputInfo> outputs = {{"a", "A", 44100, {44100, 48000}, false},
                                             {"b", "", 48000, {}, true}};
    std::vector<OutputInfo> back;
    CHECK(decode(encode(outputs).get(), &back) && back == outputs);

    vspk_levels levels{}, other;
    levels.input[7] = 1.5f;
    levels.output[1] = 0.25f;
    CHECK(decode(encode(levels).get(), &other));
    CHECK(other.input[7] == 1.5f && other.output[1] == 0.25f && other.input[0] == 0);
    for (const float bad : {-1.0f, std::nanf(""), std::numeric_limits<float>::infinity()}) {
        levels.input[3] = bad;
        CHECK(!decode(encode(levels).get(), &other));
    }
}

void test_changes() {
    Changes none, back;
    std::string why;
    CHECK(decode(encode(none).get(), &back, &why));
    CHECK(!back.output && !back.mode && !back.apps && !back.hold && !back.room);
    CHECK(!back.front_angle && !back.side_angle && !back.rear_angle);

    Changes all;
    all.output = "";
    all.mode = VSPK_MODE_ALWAYS;
    all.apps.emplace();
    all.hold = 0;
    all.buffer = {VSPK_BUFFER_STABLE, 0};
    all.margin = 16384;
    all.rendering = VSPK_RENDERING_DOWNMIX;
    all.hrtf = "";
    all.room = 1;
    all.front_angle = 5;
    all.side_angle = 120;
    all.rear_angle = 175;
    CHECK(decode(encode(all).get(), &back, &why));
    Settings s = example().settings;
    back.apply(&s);
    // The values are for the HRTF that is chosen with them; those of the old one stay with it.
    CHECK(s == (Settings{"", "Name", VSPK_MODE_ALWAYS, {}, 0, {VSPK_BUFFER_STABLE, 0}, 16384, VSPK_RENDERING_DOWNMIX, "",
                         {1, 5, 120, 175}, {{"Mine", {0.25, 22, 60, 170.5}}}}));
    Changes choice;
    choice.hrtf = "Mine";
    choice.room = 0.75;
    choice.apply(&s);
    CHECK(s.hrtf == "Mine" && s.values == (HrtfValues{0.75, 22, 60, 170.5}));
    CHECK(s.others == (std::map<std::string, HrtfValues>{{"", {1, 5, 120, 175}}}));
    choice.hrtf = "New";
    choice.room.reset();
    choice.apply(&s);
    CHECK(s.values == HrtfValues() && s.others.size() == 2 && s.values_of("Mine").room == 0.75);

    // Values for a certain one do not choose it.
    Changes of;
    of.of_hrtf = "Mine";
    of.side_angle = 80;
    CHECK(decode(encode(of).get(), &back, &why) && back.of_hrtf == "Mine" && !back.hrtf);
    const HrtfValues present = s.values;
    back.apply(&s);
    CHECK(s.hrtf == "New" && s.values == present);
    CHECK(s.values_of("Mine") == (HrtfValues{0.75, 22, 80, 170.5}));
    of.of_hrtf = "New";
    of.apply(&s);
    CHECK(s.values.side_angle == 80 && !s.others.count("New"));

    const auto refused = [](const std::function<void(Changes *)> &make) {
        Changes c, result;
        make(&c);
        std::string reason;
        CHECK(!decode(encode(c).get(), &result, &reason) && !reason.empty());
    };
    refused([](Changes *c) { c->output = std::string(1025, 'a'); });
    refused([](Changes *c) { c->output = "\xFF"; });
    refused([](Changes *c) { c->apps = {{""}}; });
    refused([](Changes *c) { c->apps = {{std::string(256, 'a')}}; });
    refused([](Changes *c) { c->apps = std::vector<std::string>(257, "a"); });
    refused([](Changes *c) { c->hold = -1; });
    refused([](Changes *c) { c->hold = std::nan(""); });
    refused([](Changes *c) { c->hold = 86401; });
    for (const std::uint32_t frames : {0u, 13u, 16385u})
        refused([frames](Changes *c) { c->buffer = {VSPK_BUFFER_FRAMES, frames}; });
    refused([](Changes *c) { c->margin = 16385; });
    refused([](Changes *c) { c->hrtf = "../x"; });
    refused([](Changes *c) { c->hrtf = ".x"; });
    refused([](Changes *c) { c->hrtf = "a\nb"; });
    refused([](Changes *c) { c->of_hrtf = "../x"; });
    refused([](Changes *c) { c->hrtf = "a", c->of_hrtf = "a", c->room = 1; });
    refused([](Changes *c) { c->room = 1.01; });
    for (const double angle : {4.9, 60.1, -30., 1e300, std::nan("")})
        refused([angle](Changes *c) { c->front_angle = angle; });
    for (const double angle : {59.9, 120.1, std::nan("")})
        refused([angle](Changes *c) { c->side_angle = angle; });
    for (const double angle : {119.9, 175.1, std::nan("")})
        refused([angle](Changes *c) { c->rear_angle = angle; });
    // One bad one is enough.
    refused([](Changes *c) { c->front_angle = 30, c->side_angle = 100, c->rear_angle = 180; });

    const XpcRef unknown = XpcRef::take(xpc_dictionary_create(nullptr, nullptr, 0));
    xpc_dictionary_set_bool(unknown.get(), "path", true);
    CHECK(!decode(unknown.get(), &back, &why));
    CHECK(!decode(nullptr, &back, &why));
    for (const char *key : {"mode", "rendering", "buffer", "margin"}) {
        for (const std::int64_t number : {std::int64_t{-1}, std::int64_t{1} << 40}) {
            const XpcRef bad = XpcRef::take(xpc_dictionary_create(nullptr, nullptr, 0));
            xpc_dictionary_set_int64(bad.get(), key, number);
            CHECK(!decode(bad.get(), &back, &why));
        }
    }
}

void test_buffer() {
    const auto passes = [](const XpcRef &value, Buffer *to) {
        const XpcRef message = XpcRef::take(xpc_dictionary_create(nullptr, nullptr, 0));
        xpc_dictionary_set_value(message.get(), "buffer", value.get());
        Changes c;
        std::string why;
        if (!decode(message.get(), &c, &why)) return false;
        *to = *c.buffer;
        return true;
    };
    Buffer b;
    for (const vspk_buffer step : {VSPK_BUFFER_LOW_LATENCY, VSPK_BUFFER_STANDARD, VSPK_BUFFER_STABLE}) {
        const std::string name = buffer_step_name(step);
        CHECK(!name.empty() && buffer_step(name) == step);
        CHECK(passes(XpcRef::take(xpc_string_create(name.c_str())), &b) && b == (Buffer{step, 0}));
    }
    CHECK(buffer_step_name(VSPK_BUFFER_FRAMES).empty() && !buffer_step(""));
    CHECK(passes(XpcRef::take(xpc_int64_create(14)), &b) && b == (Buffer{VSPK_BUFFER_FRAMES, 14}));
    for (const char *bad : {"", "Standard", "512", "stable "})
        CHECK(!passes(XpcRef::take(xpc_string_create(bad)), &b));
    CHECK(!passes(XpcRef::take(xpc_uint64_create(512)), &b));
}

void test_utf8() {
    for (const char *good : {"", "a", "\xC3\xA9", "\xE2\x82\xAC", "\xF0\x9F\x8E\xA7", "\xED\x9F\xBF"})
        CHECK(valid_utf8(good));
    for (const char *bad : {"\x80", "\xC3", "\xC0\xAF", "\xE0\x80\xAF", "\xED\xA0\x80", "\xF4\x90\x80\x80",
                            "\xF5\x80\x80\x80", "\xE2\x82", "a\xFF"})
        CHECK(!valid_utf8(bad));
}

// ---- Nonsense

std::mt19937 random_source(1);
int below(int n) { return static_cast<int>(random_source() % static_cast<unsigned>(n)); }

XpcRef nonsense(int depth) {
    switch (below(depth > 0 ? 11 : 9)) {
    case 0: return XpcRef::take(xpc_null_create());
    case 1: return XpcRef::take(xpc_int64_create(static_cast<std::int64_t>(random_source()) - (1u << 31)));
    case 2: return XpcRef::take(xpc_uint64_create(~std::uint64_t{0} >> below(64)));
    case 3: return XpcRef::take(xpc_double_create(below(2) ? std::nan("") : 1e300 * below(3)));
    case 4: return XpcRef::take(xpc_bool_create(true));
    case 5: return XpcRef::take(xpc_string_create(std::string(static_cast<std::size_t>(below(3000)), '\xC3').c_str()));
    case 6: return XpcRef::take(xpc_data_create("0123456789012345678901234567890123456789", static_cast<std::size_t>(below(41))));
    case 7: return XpcRef::take(xpc_string_create("text"));
    case 8: return XpcRef::take(xpc_int64_create(below(4)));
    case 9: {
        const XpcRef list = XpcRef::take(xpc_array_create(nullptr, 0));
        for (int i = below(5); i > 0; i--) xpc_array_append_value(list.get(), nonsense(depth - 1).get());
        return list;
    }
    default: {
        const XpcRef d = XpcRef::take(xpc_dictionary_create(nullptr, nullptr, 0));
        for (const char *key : {"settings", "status", "mode", "apps", "hrtfs", "uid", "rates"})
            if (below(2)) xpc_dictionary_set_value(d.get(), key, nonsense(depth - 1).get());
        return d;
    }
    }
}

// Replaces one value somewhere in a good message.
void damage(xpc_object_t d) {
    __block std::vector<std::string> keys;
    xpc_dictionary_apply(d, ^bool(const char *key, xpc_object_t) {
      keys.emplace_back(key);
      return true;
    });
    const std::string key = keys[static_cast<std::size_t>(below(static_cast<int>(keys.size())))];
    xpc_object_t const value = xpc_dictionary_get_value(d, key.c_str());
    if (xpc_get_type(value) == XPC_TYPE_DICTIONARY && below(4)) return damage(value);
    xpc_dictionary_set_value(d, key.c_str(), below(6) ? nonsense(2).get() : nullptr);
}

void test_nonsense() {
    int refused = 0;
    for (int i = 0; i < 20000; i++) {
        const XpcRef object = nonsense(3);
        State state;
        std::vector<OutputInfo> outputs;
        vspk_levels levels;
        Changes changes;
        std::string why;
        (void)decode(object.get(), &state);
        (void)decode(object.get(), &outputs);
        (void)decode(object.get(), &levels);
        (void)decode(object.get(), &changes, &why);
        const XpcRef good = encode(example());
        damage(good.get());
        State back;
        if (!decode(good.get(), &back)) refused++;
        else with_c_state(back, [](const vspk_control_state *c) { CHECK(c->settings); });
    }
    CHECK(refused > 15000);
}

}  // namespace

int main() {
    test_state();
    test_lists();
    test_changes();
    test_buffer();
    test_utf8();
    test_nonsense();
    return 0;
}
