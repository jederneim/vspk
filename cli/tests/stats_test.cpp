// SPDX-License-Identifier: BSL-1.0
//
// The statistics and the judgement of --check (docs/SPEC.md 7).
#include "stats.h"

#include <cmath>
#include <limits>
#include <map>
#include <vector>

#include "check.h"

namespace {

constexpr double kNan = std::numeric_limits<double>::quiet_NaN();
constexpr double kInfinity = std::numeric_limits<double>::infinity();

// Reads one flat JSON object. Values are kept as they are written; ends the test if it is not one.
class Object {
public:
    explicit Object(const std::string &line) : text_(line) {
        CHECK(line.find('\n') == std::string::npos);
        expect('{');
        do {
            const std::string key = string();
            CHECK(!values_.count(key));
            expect(':');
            space();
            const std::size_t begin = at_;
            if (text_[at_] == '"') (void)string();
            else at_ = text_.find_first_of(",} ", at_);
            CHECK(at_ != std::string::npos && at_ > begin);
            values_[key] = text_.substr(begin, at_ - begin);
            space();
        } while (text_[at_] == ',' && ++at_);
        expect('}');
        CHECK(at_ == text_.size());
    }
    const std::string &operator[](const std::string &key) const {
        if (!values_.count(key)) std::fprintf(stderr, "no %s in %s\n", key.c_str(), text_.c_str());
        CHECK(values_.count(key));
        return values_.at(key);
    }
    double number(const std::string &key) const {
        const std::string &value = (*this)[key];
        char *end = nullptr;
        const double v = std::strtod(value.c_str(), &end);
        CHECK(end == value.c_str() + value.size() && std::isfinite(v));
        return v;
    }

private:
    void space() {
        while (at_ < text_.size() && text_[at_] == ' ') at_++;
        CHECK(at_ < text_.size());
    }
    void expect(char c) {
        space();
        CHECK(text_[at_] == c);
        at_++;
    }
    std::string string() {
        expect('"');
        const std::size_t begin = at_;
        while (at_ < text_.size() && text_[at_] != '"') {
            CHECK(static_cast<unsigned char>(text_[at_]) >= 0x20);
            at_ += text_[at_] == '\\' ? 2 : 1;
        }
        CHECK(at_ < text_.size());
        return text_.substr(begin, at_++ - begin);
    }

    std::string text_;
    std::size_t at_ = 0;
    std::map<std::string, std::string> values_;
};

vspk_status running() {
    vspk_status s{};
    s.size = sizeof s;
    s.state = VSPK_STATE_RUNNING;
    s.attached = true;
    s.playing = true;
    s.seconds = 12.5;
    s.sample_rate = 48000;
    s.buffer_frames = 512;
    s.target_latency_frames = 1353;
    s.reported_latency_frames = 1384;
    s.latency_frames = 1353.25;
    s.offset_ppm = 38.5;
    s.correction_ppm = -1.25;
    s.offset_source = VSPK_OFFSET_MEASURED;
    s.callbacks = 1171;
    s.start_number = 1234567890123456789;  // a double would round it
    s.placements = 3;
    s.spare_frames = -17;
    s.least_ahead_frames = INT64_MAX;
    return s;
}

std::string line(vspk_event_type type, const char *message, const vspk_status &status) {
    const vspk_event event = {type, message, &status};
    return stats_line(event);
}

void test_json() {
    CHECK(json_string("") == "\"\"");
    CHECK(json_string("a b/c") == "\"a b/c\"");
    CHECK(json_string("\"\\") == "\"\\\"\\\\\"");
    CHECK(json_string("K\xc3\xb6nig") == "\"K\xc3\xb6nig\"");
    for (const char c : {'\n', '\t', '\r', '\x01', '\x1f'}) {
        const std::string quoted = json_string(std::string("a") + c + "b");
        CHECK(quoted.size() >= 6 && quoted[2] == '\\');
        for (const char q : quoted) CHECK(static_cast<unsigned char>(q) >= 0x20);
    }
    CHECK(json_number(1.25, 2) == "1.25" && json_number(-3, 0) == "-3");
    CHECK(std::stod(json_number(1.0 / 3, 3)) == 0.333);
    CHECK(json_number(kNan, 2) == "null");
    CHECK(json_number(kInfinity, 2) == "null" && json_number(-kInfinity, 0) == "null");
}

void test_names() {
    CHECK(std::string(state_name(VSPK_STATE_STOPPED)) == "stopped");
    CHECK(std::string(state_name(VSPK_STATE_STARTING)) == "starting");
    CHECK(std::string(state_name(VSPK_STATE_RUNNING)) == "running");
    CHECK(std::string(state_name(VSPK_STATE_MISSING)) == "missing");
    CHECK(std::string(state_name(VSPK_STATE_IDLE)) == "idle");
    CHECK(std::string(mode_name(VSPK_MODE_ALWAYS)) == "always");
    CHECK(std::string(mode_name(VSPK_MODE_ON_DEMAND)) == "on-demand");
    CHECK(std::string(mode_name(VSPK_MODE_APPS)) == "apps");
}

void test_modes() {
    vspk_status s = running();
    s.mode = VSPK_MODE_ALWAYS;
    CHECK(Object(line(VSPK_ROUTER_EVENT_STATUS, "", s))["mode"] == "\"always\"");
    s.mode = VSPK_MODE_APPS;
    CHECK(Object(line(VSPK_ROUTER_EVENT_STATUS, "", s))["mode"] == "\"apps\"");
    s.mode = VSPK_MODE_ON_DEMAND;
    s.state = VSPK_STATE_IDLE;
    s.playing = false;
    s.latency_frames = kNan;
    for (const vspk_event_type type : {VSPK_ROUTER_EVENT_STATUS, VSPK_ROUTER_EVENT_STATE}) {
        const Object o(line(type, "idle", s));
        CHECK(o["mode"] == "\"on-demand\"" && o["state"] == "\"idle\"");
        CHECK(o["attached"] == "true" && o["playing"] == "false" && o["latency"] == "null");
    }
}

void test_line() {
    vspk_status s = running();
    s.late_frames = 1;
    s.lost_frames = 2;
    s.missed_frames = 3;
    s.skipped_frames = 4;
    s.clipped_samples = 5;
    s.output_restarts = 6;
    s.recording_lost_frames = 7;
    const Object o(line(VSPK_ROUTER_EVENT_STATUS, "", s));
    CHECK(o["event"] == "\"status\"" && o.number("time") == 12.5);
    CHECK(o["state"] == "\"running\"" && o["attached"] == "true" && o["playing"] == "true");
    CHECK(o["rate"] == "48000" && o["buffer"] == "512");
    CHECK(o["target"] == "1353" && o["reported"] == "1384");
    CHECK(std::fabs(o.number("latency") - 1353.25) < 0.06);
    CHECK(std::fabs(o.number("offset_ppm") - 38.5) < 0.01);
    CHECK(std::fabs(o.number("correction_ppm") + 1.25) < 0.01);
    CHECK(o["offset_source"] == "\"measured\"");
    CHECK(o["callbacks"] == "1171" && o["start"] == "1234567890123456789");
    CHECK(o["placements"] == "3" && o["spare"] == "-17" && o["ahead"] == "null");
    CHECK(o["late"] == "1" && o["lost"] == "2" && o["missed"] == "3" && o["skipped"] == "4");
    CHECK(o["clipped"] == "5" && o["restarts"] == "6" && o["recording_lost"] == "7");

    s = running();
    s.state = VSPK_STATE_MISSING;
    s.attached = s.playing = false;
    s.latency_frames = kNan;
    s.offset_source = VSPK_OFFSET_NONE;
    s.start_number = UINT64_MAX;
    const Object missing(line(VSPK_ROUTER_EVENT_STATE, "missing", s));
    CHECK(missing["event"] == "\"state\"" && missing["message"] == "\"missing\"");
    CHECK(missing["state"] == "\"missing\"" && missing["attached"] == "false");
    CHECK(missing["playing"] == "false" && missing["latency"] == "null");
    CHECK(missing["offset_source"] == "\"none\"" && missing["start"] == "18446744073709551615");

    s.offset_source = VSPK_OFFSET_SAVED;
    const Object error(line(VSPK_ROUTER_EVENT_ERROR, "a \"bad\"\nthing", s));
    CHECK(error["event"] == "\"error\"" && error["offset_source"] == "\"saved\"");
    CHECK(error["message"] == json_string("a \"bad\"\nthing"));
    CHECK(Object(line(VSPK_ROUTER_EVENT_SOUND_STARTED, "x", s))["event"] == "\"start\"");
    CHECK(Object(line(VSPK_ROUTER_EVENT_SOUND_REPLACED, "x", s))["event"] == "\"replaced\"");
    CHECK(Object(line(VSPK_ROUTER_EVENT_RESTARTED, "x", s))["event"] == "\"restart\"");
}

Check run_with(const vspk_status &status) {
    Check check;
    const vspk_status good = running();
    const vspk_event first = {VSPK_ROUTER_EVENT_STATUS, "", &good};
    const vspk_event second = {VSPK_ROUTER_EVENT_STATUS, "", &status};
    check.add(first);
    check.add(second);
    return check;
}
bool passes(const vspk_status &status) { return run_with(status).failures(status).empty(); }

void test_check() {
    CHECK(passes(running()));

    const auto fails_on = [](std::uint64_t vspk_status::*counter) {
        vspk_status s = running();
        s.*counter = 1;
        const std::string failures = run_with(s).failures(s);
        return !failures.empty() && failures.find_first_not_of('\n') != std::string::npos;
    };
    CHECK(fails_on(&vspk_status::late_frames));
    CHECK(fails_on(&vspk_status::lost_frames));
    CHECK(fails_on(&vspk_status::missed_frames));
    CHECK(fails_on(&vspk_status::output_restarts));
    CHECK(fails_on(&vspk_status::recording_lost_frames));
    CHECK(!fails_on(&vspk_status::skipped_frames));

    // Each has a line of its own.
    vspk_status two = running();
    two.late_frames = 10;
    const std::string one = run_with(two).failures(two);
    two.output_restarts = 1;
    const auto lines = [](const std::string &t) {
        return std::count(t.begin(), t.end(), '\n') + (t.empty() || t.back() == '\n' ? 0 : 1);
    };
    CHECK(lines(one) == 1 && lines(run_with(two).failures(two)) == 2);

    // An output that never played
    vspk_status silent{};
    silent.size = sizeof silent;
    silent.state = VSPK_STATE_STARTING;
    silent.attached = true;
    silent.sample_rate = 48000;
    silent.target_latency_frames = 1353;
    silent.latency_frames = kNan;
    Check never;
    const vspk_event event = {VSPK_ROUTER_EVENT_STATUS, "", &silent};
    never.add(event);
    CHECK(!never.failures(silent).empty());

    // The latency: 1 ms at the rate of the moment.
    vspk_status s = running();
    s.latency_frames = 1353 + 47;
    CHECK(passes(s));
    s.latency_frames = 1353 - 47;
    CHECK(passes(s));
    s.latency_frames = 1353 + 49;
    CHECK(!passes(s));
    s.latency_frames = 1353 - 49;
    CHECK(!passes(s));
    s.sample_rate = 96000;
    CHECK(passes(s));
    s.latency_frames = 1353 - 97;
    CHECK(!passes(s));
    s = running();
    s.latency_frames = kNan;  // not measured
    CHECK(passes(s));

    // One bad second is enough, and is remembered with its sign.
    Check check;
    CHECK(check.worst_frames() == 0 && check.worst_seconds() == 0);
    s = running();
    for (const double error : {3.0, -96.0, 10.0}) {
        s.latency_frames = 1353 + error;
        const vspk_event e = {VSPK_ROUTER_EVENT_STATUS, "", &s};
        check.add(e);
    }
    CHECK(check.worst_frames() == -96 && std::fabs(check.worst_seconds() + 0.002) < 1e-9);
    CHECK(!check.failures(running()).empty());
}

// The judgement of a run that goes through these states. `seconds` = also a status event in it.
struct Step {
    vspk_state state;
    bool seconds = true;
};
bool passes(const std::vector<Step> &steps) {
    Check check;
    vspk_status s = running();
    s.mode = VSPK_MODE_ON_DEMAND;
    s.callbacks = 0;
    for (const Step &step : steps) {
        s.state = step.state;
        s.playing = s.state == VSPK_STATE_RUNNING;
        s.latency_frames = s.playing ? 1353 : kNan;
        s.seconds += 1;
        if (s.playing) s.callbacks += 94;
        const vspk_event change = {VSPK_ROUTER_EVENT_STATE, "x", &s};
        check.add(change);
        const vspk_event second = {VSPK_ROUTER_EVENT_STATUS, "", &s};
        if (step.seconds) check.add(second);
    }
    return check.failures(s).empty();
}

// "An output that never played or did not play all the time (except while idle)" fails.
void test_check_with_idle() {
    constexpr Step kIdle = {VSPK_STATE_IDLE};
    constexpr Step kRunning = {VSPK_STATE_RUNNING};
    constexpr Step kStarting = {VSPK_STATE_STARTING};
    constexpr Step kMissing = {VSPK_STATE_MISSING};
    constexpr Step kBriefly = {VSPK_STATE_STARTING, false};
    constexpr Step kEnd = {VSPK_STATE_STOPPED, false};  // the last event of every run

    CHECK(passes({kRunning, kEnd}));
    CHECK(passes({kIdle, kEnd}));
    CHECK(passes({kIdle, kBriefly, kRunning, kEnd}));
    CHECK(passes({kIdle, kStarting, kRunning, kEnd}));  // a second may end while it starts
    CHECK(passes({kRunning, kIdle, kEnd}));
    CHECK(passes({kStarting, kRunning, kEnd}));
    CHECK(!passes({kStarting, kStarting, kStarting, kRunning, kEnd}));
    CHECK(passes({kIdle, kBriefly, kRunning, kIdle, kBriefly, kRunning, kIdle, kEnd}));

    // Idle excuses nothing else, neither before nor after it.
    CHECK(!passes({kIdle, kStarting, kStarting, kStarting, kEnd}));
    CHECK(!passes({kIdle, kStarting, kStarting, kStarting, kIdle, kEnd}));
    CHECK(!passes({kRunning, kIdle, kStarting, kStarting, kStarting, kEnd}));
    CHECK(!passes({kIdle, kBriefly, kRunning, kStarting, kStarting, kRunning, kIdle, kEnd}));
    CHECK(!passes({kIdle, kMissing, kEnd}));
    CHECK(!passes({kRunning, kMissing, kRunning, kIdle, kEnd}));

    // Nor do the counters.
    vspk_status s = running();
    s.state = VSPK_STATE_IDLE;
    s.playing = false;
    s.latency_frames = kNan;
    CHECK(passes(s));
    s.skipped_frames = 5000;
    CHECK(passes(s));
    s.output_restarts = 1;
    CHECK(!passes(s));
    s.output_restarts = 0;
    s.late_frames = 1;
    CHECK(!passes(s));
}

}  // namespace

int main() {
    test_json();
    test_names();
    test_modes();
    test_line();
    test_check();
    test_check_with_idle();
    return 0;
}
