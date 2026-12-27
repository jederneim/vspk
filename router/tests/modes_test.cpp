// SPDX-License-Identifier: BSL-1.0
//
// The operating modes, written from the specification (docs/SPEC.md 3.5, 5.1, 5.4, 5.6, 5.7, 8, 9):
// the whole Router in the world of fakes.h.
//
//   modes_test TEST_BROKER [SCENARIO or GROUP]
#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "rig.h"

namespace {

using namespace fake;
using Signal = Driver::Signal;

constexpr vspk_mode kOnDemand = VSPK_MODE_ON_DEMAND;
constexpr vspk_mode kAlways = VSPK_MODE_ALWAYS;
constexpr vspk_mode kApps = VSPK_MODE_APPS;
constexpr const char *kPlayer = "com.example.Player";
constexpr const char *kOther = "com.example.Other";
constexpr vspk::OutputTiming kHuge = {8192, 73, 0};  // the target exceeds half the ring

// "The hold time is at least the reported latency and 0.1 s."
constexpr double shortest_hold(vspk::OutputTiming t, std::uint32_t rate = 48000) {
    return static_cast<double>(2 * t.buffer_frames + t.safety_offset + kMargin + t.latency) / rate +
           0.1;
}
constexpr double kLate = 1.5;  // allowed on top of a hold time, for a loaded machine

// ---- What apps do

void begin_use(Rig &rig, Signal signal = Signal::kNumbers) {
    rig.driver->play(signal);
    rig.world->use(true);
}
// Returns a time that is not after the end.
std::uint64_t end_use(Rig &rig) {
    const std::uint64_t ended = now();
    rig.driver->play(Signal::kNone);
    rig.world->use(false);
    return ended;
}

// ---- What the router does

bool is_idle(Rig &rig) {
    const vspk_status s = rig.router->status();
    return s.state == VSPK_STATE_IDLE && s.attached && !s.playing && rig.world->outputs == 0;
}

void start_idle(Rig &rig) {
    CHECK(rig.router->start() == VSPK_OK);
    CHECK(is_idle(rig) && rig.world->open_count() == 0);
}

// The sound is on target in every mode.
void plays(Rig &rig, std::uint32_t rate = 48000, std::uint32_t target = kTarget) {
    // The rate first: until it has changed the old output may still run.
    EVENTUALLY(rig.router->status().sample_rate == rate);
    EVENTUALLY(rig.driver->config().output_rate == rate && rig.driver->rate() == rate);
    EVENTUALLY(rig.runs() && rig.router->status().playing);
    rig.check_sound();
    CHECK(rig.router->status().target_latency_frames == target);
    CHECK(rig.world->outputs == 1);
}

// Seconds from `since` until the output is closed.
double closes_after(Rig &rig, std::uint64_t since) {
    EVENTUALLY(rig.world->outputs == 0);
    return seconds_since(since);
}
// It goes on for the hold time after `since`, and then the state is idle.
void holds(Rig &rig, std::uint64_t since, double hold) {
    const double seconds = closes_after(rig, since);
    if (seconds < hold - 0.002 || seconds > hold + kLate)
        std::fprintf(stderr, "closed after %.3f s, hold time %.3f s\n", seconds, hold);
    CHECK(seconds >= hold - 0.002 && seconds <= hold + kLate);
    EVENTUALLY(is_idle(rig));
}

// What the virtual device was told and what status() says.
void published(Rig &rig, std::uint32_t rate, vspk::OutputTiming timing) {
    const std::uint32_t target = 2 * timing.buffer_frames + timing.safety_offset + kMargin;
    EVENTUALLY(rig.driver->config().configured && rig.driver->config().output_rate == rate &&
               rig.driver->config().latency_frames == target + timing.latency);
    EVENTUALLY(rig.router->status().sample_rate == rate);
    const vspk_status s = rig.router->status();
    CHECK(s.target_latency_frames == target && s.buffer_frames == timing.buffer_frames);
    CHECK(s.reported_latency_frames == target + timing.latency);
}

// Nothing opens an output for a while: longer than the look that comes once a second.
void stays_closed(Rig &rig, int opens, double seconds = 1.2) {
    sleep_seconds(seconds);
    CHECK(rig.world->open_count() == opens && rig.world->outputs == 0);
}

long fall_asleep(Rig &rig) {
    const std::uint64_t asked = now();
    const long token = rig.world->sleep();
    EVENTUALLY(rig.world->may_sleep(token));
    const World::AllowedSleep allowed = rig.world->allowed_sleep(token);
    CHECK(static_cast<double>(allowed.at - asked) / ticks_per_second() < 2);
    CHECK(allowed.outputs == 0 && allowed.threads == 0);
    EVENTUALLY(rig.state() == VSPK_STATE_STOPPED);
    return token;
}

int restart_events(Rig &rig) { return rig.log.count(VSPK_ROUTER_EVENT_RESTARTED); }
int errors(Rig &rig) { return rig.log.count(VSPK_ROUTER_EVENT_ERROR); }

// Neither events nor counters say that an output was built anew.
void never_restarted(Rig &rig) {
    CHECK(rig.router->status().output_restarts == 0 && restart_events(rig) == 0);
}

// Waits for the event that comes once a second, and then for a part of a second.
void wait_for_phase(Rig &rig, double phase) {
    const int events = rig.log.count(VSPK_ROUTER_EVENT_STATUS);
    EVENTUALLY(rig.log.count(VSPK_ROUTER_EVENT_STATUS) > events);
    sleep_seconds(phase);
}

std::int64_t index_in_sound(std::int64_t number) { return number & ((1 << 24) - 1); }

// With the hold time 0, from idle to idle. A sound begins 0.1 s after the output is asked for; that
// may be too short on a loaded machine, but not every time.
void next_sound_is_complete(Rig &rig) {
    bool complete = false;
    for (int i = 0; i < 6 && !complete; i++) {
        sleep_seconds(0.3);  // the end of the last sound was written ahead; now it is due
        const std::size_t from = rig.world->block_count();
        begin_use(rig);
        EVENTUALLY(listen(*rig.world, *rig.driver, from).frames > 5000);
        const Heard heard = listen(*rig.world, *rig.driver, from);
        end_use(rig);
        EVENTUALLY(is_idle(rig));
        complete = index_in_sound(heard.first) == Driver::kFirstWritten && heard.jumps == 0;
    }
    CHECK(complete);
}

// That a running sound goes on, whatever is done meanwhile.
class Undisturbed {
public:
    explicit Undisturbed(Rig &rig)
        : rig_(rig), opens_(rig.world->open_count()), from_(rig.world->block_count()),
          before_(rig.router->status()) {}
    void check() const {
        const vspk_status s = rig_.router->status();
        CHECK(rig_.world->open_count() == opens_ && rig_.world->outputs == 1);
        CHECK(s.output_restarts == before_.output_restarts);
        CHECK(s.placements == before_.placements && s.start_number == before_.start_number);
        CHECK(s.skipped_frames == before_.skipped_frames);
        const Heard heard = listen(*rig_.world, *rig_.driver, from_);
        CHECK(heard.frames > 1000);
        // Late frames are those that this process has written too late.
        CHECK(heard.jumps == 0 || s.late_frames > before_.late_frames);
    }

private:
    Rig &rig_;
    const int opens_;
    const std::size_t from_;
    const vspk_status before_;
};

// That no sound is reported or counted.
class NoSound {
public:
    explicit NoSound(Rig &rig) : rig_(rig), events_(events()), before_(rig.router->status()) {}
    void check() const {
        sleep_seconds(1.2);  // sounds are noticed up to a second later
        const vspk_status s = rig_.router->status();
        CHECK(events() == events_);
        CHECK(s.placements == before_.placements && s.start_number == before_.start_number);
        CHECK(s.spare_frames == before_.spare_frames);
        CHECK(s.skipped_frames == before_.skipped_frames);
        CHECK(s.missed_frames == before_.missed_frames);
        CHECK(s.late_frames == before_.late_frames && s.lost_frames == before_.lost_frames);
        CHECK(!s.playing);
    }

private:
    int events() const {
        return rig_.log.count(VSPK_ROUTER_EVENT_SOUND_STARTED) +
               rig_.log.count(VSPK_ROUTER_EVENT_SOUND_REPLACED);
    }
    Rig &rig_;
    const int events_;
    const vspk_status before_;
};

// ---- On demand

// "If the output is not wanted, _start does not start it: it publishes what the output has, and
// returns in the state idle."
void starts_idle() {
    Rig rig(Mode{kOnDemand, 0});
    Driver &driver = *rig.driver;
    for (int i = 0; i < 2; i++) {
        const std::uint64_t begun = now();
        start_idle(rig);
        CHECK(seconds_since(begun) < 1.5);
        const vspk_status s = rig.router->status();
        CHECK(s.mode == kOnDemand && s.callbacks == 0 && std::isnan(s.latency_frames));
        CHECK(s.start_number == 0 && s.placements == 0);
        published(rig, 48000, kTiming);
        EVENTUALLY(driver.notified_config().configured);
        const vspk_config c = driver.notified_config();
        CHECK(c.rate_count == 3 && c.rates[0] == 44100 && c.rates[1] == 48000 &&
              c.rates[2] == 96000);
        EVENTUALLY(driver.status().state == VSPK_OUTPUT_IDLE);
        CHECK(driver.status().mode == VSPK_MODE_ON_DEMAND && driver.status().target == kTarget);
        EVENTUALLY(rig.log.saw_state(VSPK_STATE_IDLE));

        if (i == 0) {
            Liveness liveness(rig);
            liveness.watch(3);
            liveness.check();
            CHECK(is_idle(rig) && rig.world->open_count() == 0);
        }
        rig.router->stop();
        rig.check_stopped();
        CHECK(driver.device().configured && driver.device().output_rate == 48000);
    }
    CHECK(!rig.log.saw_state(VSPK_STATE_STARTING) && !rig.log.saw_state(VSPK_STATE_RUNNING));
    never_restarted(rig);
    CHECK(errors(rig) == 0);

    start_idle(rig);
    next_sound_is_complete(rig);
    rig.destroy();
    EVENTUALLY(!driver.has_router());
    sleep_seconds(1.1);  // a late callback would fail in enter()
}

// "Starts on IsRunningSomewhere, not by polling." With a look once a second, one of the two phases
// would take at least half a second.
void reacts_to_notifications() {
    Rig rig(Mode{kOnDemand, 0});
    start_idle(rig);
    for (const double phase : {0.1, 0.6}) {
        double on = INFINITY;
        double off = INFINITY;
        for (int i = 0; i < 5 && (on > 0.2 || off > 0.35); i++) {
            wait_for_phase(rig, phase);
            const int opens = rig.world->open_count();
            const std::uint64_t begun = now();
            begin_use(rig);
            EVENTUALLY(rig.world->open_count() > opens);
            on = std::min(on, static_cast<double>(rig.world->open_time(opens + 1) - begun) /
                                  ticks_per_second());
            EVENTUALLY(rig.runs());
            wait_for_phase(rig, phase);
            off = std::min(off, closes_after(rig, end_use(rig)));
            EVENTUALLY(is_idle(rig));
        }
        std::printf("     on after %.3f s, off after %.3f s\n", on, off);
        CHECK(on <= 0.2 && off <= 0.35);
    }
}

void works_without_notifications() {
    Rig rig(Mode{kOnDemand, 0});
    start_idle(rig);
    rig.world->listeners = false;
    for (int i = 0; i < 2; i++) {
        const int opens = rig.world->open_count();
        const std::uint64_t begun = now();
        begin_use(rig);
        EVENTUALLY(rig.world->open_count() > opens);
        CHECK(static_cast<double>(rig.world->open_time(opens + 1) - begun) / ticks_per_second() <
              2);
        plays(rig);
        CHECK(closes_after(rig, end_use(rig)) < 2 + shortest_hold(kTiming));
        EVENTUALLY(is_idle(rig));
    }
}

void keeps_the_hold_time() {
    constexpr double kHold = 0.7;
    Rig rig(Mode{kOnDemand, kHold});
    start_idle(rig);
    begin_use(rig);
    plays(rig);
    sleep_seconds(kHold);  // it does not count from the beginning
    CHECK(rig.runs());
    holds(rig, end_use(rig), kHold);

    // The output runs on meanwhile, and a new use keeps it.
    begin_use(rig);
    plays(rig);
    bool kept = false;
    for (int i = 0; i < 6 && !kept; i++) {
        const int opens = rig.world->open_count();
        const std::uint64_t ended = end_use(rig);
        sleep_seconds(0.3);
        const vspk_status s = rig.router->status();
        const std::uint64_t callbacks = rig.world->output_callbacks;
        sleep_seconds(0.1);
        const bool called = rig.world->output_callbacks > callbacks;
        begin_use(rig);
        const bool in_time = seconds_since(ended) < kHold - 0.1;
        sleep_seconds(kHold + 0.4);
        plays(rig);
        if (!in_time) continue;
        CHECK(s.state == VSPK_STATE_RUNNING && !s.playing && called);
        CHECK(rig.world->open_count() == opens);
        kept = true;
    }
    CHECK(kept);
    holds(rig, end_use(rig), kHold);
    never_restarted(rig);
    CHECK(rig.router->status().late_frames == 0 && rig.router->status().lost_frames == 0);
}

// "The hold time is at least the reported latency and 0.1 s, so that the end of a sound is played."
void plays_the_end() {
    Rig rig(Mode{kOnDemand, 0});
    start_idle(rig);
    for (const vspk::OutputTiming timing : {kTiming, vspk::OutputTiming{4096, 73, 31}}) {
        const std::uint32_t target = 2 * timing.buffer_frames + 73 + kMargin;
        rig.world->set_timing("a", timing);
        published(rig, 48000, timing);
        begin_use(rig);
        plays(rig, 48000, target);
        const std::size_t from = rig.world->block_count();
        const std::uint64_t ended = end_use(rig);
        holds(rig, ended, shortest_hold(timing));
        const Heard heard = listen(*rig.world, *rig.driver, from);
        CHECK(heard.last >= 0);
        double per_frame = 0;
        CHECK(rig.driver->presented(heard.last, &per_frame) >= static_cast<double>(ended));
    }
}

// "Frames already due are skipped, so the latency is the same as in the other modes." "Going from
// idle to playing is a normal start: not counted as a restart, only changes of the state."
void starts_slowly() {
    Rig rig(Mode{kOnDemand, 0});
    start_idle(rig);
    published(rig, 48000, kTiming);
    locked(rig, [](World &w) { w.start_delay = 0.4; });
    for (int i = 1; i <= 2; i++) {
        const vspk_status before = rig.router->status();
        const std::size_t from = rig.world->block_count();
        begin_use(rig);
        plays(rig);
        const vspk_status s = rig.router->status();
        const Heard heard = listen(*rig.world, *rig.driver, from);
        const auto first = static_cast<std::uint64_t>(index_in_sound(heard.first));
        const std::uint64_t skipped = s.skipped_frames - before.skipped_frames;
        CHECK(first > Driver::kFirstWritten && skipped > 0);
        CHECK(skipped <= first && skipped + Driver::kFirstWritten >= first);
        CHECK(s.spare_frames < 0 && s.placements == before.placements + 1);
        CHECK(s.start_number == rig.driver->start_number());
        CHECK(s.late_frames == 0 && s.lost_frames == 0 && s.missed_frames == 0);
        EVENTUALLY(rig.log.count(VSPK_ROUTER_EVENT_SOUND_STARTED) == i);
        end_use(rig);
        EVENTUALLY(is_idle(rig));
    }
    CHECK(rig.log.saw_state(VSPK_STATE_RUNNING));
    CHECK(rig.log.count(VSPK_ROUTER_EVENT_SOUND_REPLACED) == 0 && errors(rig) == 0);
    never_restarted(rig);
    CHECK(rig.driver->published().size() == 1);  // the starts published nothing new
}

void starts_in_use() {
    Rig rig(Mode{kOnDemand, 0.3});
    begin_use(rig);
    CHECK(rig.router->start() == VSPK_OK);
    CHECK(rig.runs() && rig.world->open_count() == 1);
    published(rig, 48000, kTiming);
    CHECK(rig.driver->callbacks_at_config() > 0);
    plays(rig);
    holds(rig, end_use(rig), 0.3);
    never_restarted(rig);
}

// "Starting the router fails if the output does not exist at that moment, or cannot be used, in
// every mode."
void fails_to_start() {
    Rig rig(Mode{kOnDemand, 0});
    World &world = *rig.world;
    const auto fails = [&](vspk_result expected) {
        CHECK(rig.router->start() == expected);
        rig.check_stopped();
        CHECK(!rig.driver->config().configured && world.open_count() == 0);
    };
    for (const vspk_mode mode : {kOnDemand, kApps}) {
        rig.router->set_mode(mode, {kPlayer});
        world.remove("a");
        fails(VSPK_ERROR_DEVICE_NOT_FOUND);
        world.add("a", 48000, kTiming);
        locked(rig, [](World &w) { w.refused.insert("a"); });
        fails(VSPK_ERROR_DEVICE_REFUSED);
        locked(rig, [](World &w) { w.refused.clear(); });
        world.add("a", 48000, kHuge);
        fails(VSPK_ERROR_DEVICE_REFUSED);
        world.add("a", 48000, kTiming);
    }
    // In use, it must also open.
    world.use(true);
    locked(rig, [](World &w) { w.open_fails = true; });
    fails(VSPK_ERROR_OUTPUT);
    locked(rig, [](World &w) { w.open_fails = false; });
    world.use(false);
    start_idle(rig);
    CHECK(rig.router->start() == VSPK_ERROR_STATE);
    CHECK(is_idle(rig));
    next_sound_is_complete(rig);
}

// A sound that plays and ends while no output is open.
void unheard_sound(Rig &rig) {
    rig.driver->play(Signal::kNumbers);
    sleep_seconds(0.4);
    rig.driver->play(Signal::kNone);
    sleep_seconds(0.6);  // what was written ahead is due by then
}

// "A sound of which nothing is left to play when the output gets to it is ignored: it is neither
// placed nor counted nor reported."
void ignores_ended_sounds() {
    Rig rig(Mode{kAlways, 0});
    {
        const NoSound none(rig);
        unheard_sound(rig);
        CHECK(rig.router->start() == VSPK_OK);
        CHECK(rig.runs());
        none.check();
        CHECK(rig.router->status().start_number == 0);
    }
    rig.router->set_mode(kOnDemand, {});
    EVENTUALLY(is_idle(rig));
    {
        const NoSound none(rig);
        unheard_sound(rig);
        rig.router->set_mode(kAlways, {});
        EVENTUALLY(rig.runs());
        none.check();
    }
    // One that was heard, and then another output for another reason.
    begin_use(rig);
    plays(rig);
    end_use(rig);
    EVENTUALLY(rig.log.count(VSPK_ROUTER_EVENT_SOUND_STARTED) == 1);
    sleep_seconds(0.5);
    {
        const NoSound none(rig);
        const int opens = rig.world->open_count();
        rig.world->set_timing("a", kOtherTiming);
        EVENTUALLY(rig.world->open_count() > opens);
        none.check();
    }
    begin_use(rig);
    plays(rig, 48000, kOtherTarget);
    EVENTUALLY(rig.log.count(VSPK_ROUTER_EVENT_SOUND_STARTED) == 2);
    CHECK(rig.log.count(VSPK_ROUTER_EVENT_SOUND_REPLACED) == 0);
}

// ---- Changes while it is idle

// "It publishes at once instead of waiting", "and leaves nothing pending that could drop the start
// of the next sound".
void rate_changes_in_idle() {
    Rig rig(Mode{kOnDemand, 0});
    Driver &driver = *rig.driver;
    start_idle(rig);
    double soonest = INFINITY;
    int opens = 0;
    std::vector<Driver::Published> all = {{48000, kTarget + kTiming.latency}};
    for (const std::uint32_t rate : {44100u, 96000u, 48000u}) {
        wait_for_phase(rig, 0.1);  // long before the next look
        const std::uint64_t changed = now();
        rig.world->set_rate("a", rate);
        EVENTUALLY(driver.notified_config().output_rate == rate);
        soonest = std::min(soonest, seconds_since(changed));
        published(rig, rate, kTiming);
        CHECK(is_idle(rig) && rig.world->open_count() == opens);
        EVENTUALLY(driver.rate() == rate);
        all.push_back({rate, kTarget + kTiming.latency});
        if (rate == 96000) continue;
        begin_use(rig);
        plays(rig, rate);
        end_use(rig);
        EVENTUALLY(is_idle(rig));
        next_sound_is_complete(rig);
        opens = rig.world->open_count();
        CHECK(driver.published() == all);
    }
    CHECK(soonest < 0.5);
    never_restarted(rig);
}

// "It computes the target again and loads the offset for the new rate." The clock request goes on.
void loads_offsets_in_idle() {
    Rig rig(true, true,
            std::make_unique<FakeOffsets>(
                FakeOffsets::Offsets{{{"a", 48000}, 120}, {{"a", 44100}, -80}}),
            Mode{kOnDemand, 0});
    const auto uses = [&](std::uint32_t rate, double ppm) {
        published(rig, rate, kTiming);
        EVENTUALLY(rig.router->status().offset_ppm == ppm);
        CHECK(rig.router->status().offset_source == VSPK_OFFSET_SAVED);
        const double nominal = ticks_per_second() / rate;
        EVENTUALLY(rig.driver->rate() == rate && rig.driver->clock().valid &&
                   std::fabs((rig.driver->clock().ticks_per_frame / nominal - 1) * 1e6 + ppm) < 1);
    };
    start_idle(rig);
    uses(48000, 120);
    rig.world->set_rate("a", 44100);
    uses(44100, -80);
    CHECK(is_idle(rig) && rig.world->open_count() == 0);
}

// "A client's request is applied to the output, also to an idle one."
void client_asks_in_idle() {
    Rig rig(Mode{kOnDemand, 0});
    World &world = *rig.world;
    using Rates = std::vector<std::uint32_t>;
    start_idle(rig);
    published(rig, 48000, kTiming);
    locked(rig, [](World &w) { w.rate_delay = 0.2; });
    rig.driver->request_rate(44100);
    published(rig, 44100, kTiming);
    CHECK(world.rates_asked() == Rates{44100});
    CHECK(is_idle(rig) && world.open_count() == 0);

    // Refused: both stay, and the router reports an error. Not offered: ignored.
    locked(rig, [](World &w) { w.refused_rates.insert(96000); });
    CHECK(errors(rig) == 0);
    rig.driver->request_rate(96000);
    EVENTUALLY(errors(rig) == 1);
    rig.driver->request_rate(88200);
    sleep_seconds(1.3);
    CHECK(world.rates_asked() == (Rates{44100, 96000}));
    published(rig, 44100, kTiming);
    CHECK(is_idle(rig) && world.open_count() == 0);

    rig.driver->request_rate(48000);
    published(rig, 48000, kTiming);
    EVENTUALLY(rig.driver->rate() == 48000);
    CHECK(world.rates_asked() == (Rates{44100, 96000, 48000}));
    CHECK(rig.driver->published().size() == 3);
    next_sound_is_complete(rig);
}

void timing_changes_in_idle() {
    Rig rig(Mode{kOnDemand, 0});
    start_idle(rig);
    for (const vspk::OutputTiming timing :
         {kOtherTiming, vspk::OutputTiming{256, 100, 50}, kTiming}) {
        rig.world->set_timing("a", timing);
        published(rig, 48000, timing);
        CHECK(is_idle(rig) && rig.world->open_count() == 0);
    }
    rig.world->set_timing("a", kOtherTiming);
    published(rig, 48000, kOtherTiming);
    begin_use(rig);
    plays(rig, 48000, kOtherTarget);
    end_use(rig);
    EVENTUALLY(is_idle(rig));

    // One that does not fit into the ring passes.
    const int opens = rig.world->open_count();
    rig.world->set_timing("a", kHuge);
    stays_closed(rig, opens);
    CHECK(rig.state() != VSPK_STATE_STOPPED);
    rig.world->set_timing("a", kTiming);
    EVENTUALLY(is_idle(rig));
    published(rig, 48000, kTiming);
    begin_use(rig);
    plays(rig);
    never_restarted(rig);
}

// "While it is idle, the router keeps to what the output had when it was open, until what it shows
// changes or it has another rate or ID."
void latency_differs_when_open() {
    Rig rig(Mode{kOnDemand, 0});
    World &world = *rig.world;
    const vspk::OutputTiming open = {512, 90, 60};
    const std::uint32_t open_target = 2 * 512 + 90 + kMargin;
    const Driver::Published as_closed = {48000, kTarget + kTiming.latency};
    const Driver::Published as_open = {48000, open_target + open.latency};
    locked(rig, [&](World &w) { w.open_timings["a"] = open; });
    start_idle(rig);
    published(rig, 48000, kTiming);

    std::vector<Driver::Published> all = {as_closed, as_open};
    const auto use = [&](std::uint32_t rate) {
        const int opens = world.open_count();
        begin_use(rig);
        plays(rig, rate, open_target);
        published(rig, rate, open);
        end_use(rig);
        EVENTUALLY(is_idle(rig));
        sleep_seconds(1.1);  // over a look
        CHECK(is_idle(rig) && world.open_count() == opens + 1);
        published(rig, rate, open);
        CHECK(rig.driver->published() == all);
    };
    use(48000);
    use(48000);

    // It shows something else.
    const vspk::OutputTiming other = {512, 73, 44};
    world.set_timing("a", other);
    published(rig, 48000, other);
    all.push_back({48000, kTarget + other.latency});
    all.push_back(as_open);
    use(48000);

    // Another rate.
    world.set_rate("a", 44100);
    published(rig, 44100, other);
    EVENTUALLY(rig.driver->rate() == 44100);
    all.push_back({44100, kTarget + other.latency});
    all.push_back({44100, open_target + open.latency});
    use(44100);
    never_restarted(rig);
}

// An output that shows a timing it was not opened with "is rebuilt only once for that timing", not
// at every sound.
void timing_never_fits() {
    Rig rig(Mode{kOnDemand, 0});
    World &world = *rig.world;
    start_idle(rig);
    published(rig, 48000, kTiming);
    locked(rig, [](World &w) { w.shown_timings["a"] = {512, 73, 50}; });
    begin_use(rig);
    sleep_seconds(2.5);
    plays(rig);
    CHECK(world.open_count() <= 2);
    end_use(rig);
    EVENTUALLY(is_idle(rig));
    const std::vector<Driver::Published> all = rig.driver->published();
    for (int i = 0; i < 2; i++) {
        const int opens = world.open_count();
        begin_use(rig);
        plays(rig);
        sleep_seconds(1.2);
        CHECK(world.open_count() == opens + 1);
        end_use(rig);
        EVENTUALLY(is_idle(rig));
        sleep_seconds(1.1);
        CHECK(is_idle(rig));
        CHECK(rig.driver->published() == all);
    }
}

// "If the output goes away the state is missing, and idle again when it returns."
void output_returns_in_idle() {
    Rig rig(Mode{kOnDemand, 0});
    World &world = *rig.world;
    start_idle(rig);
    published(rig, 48000, kTiming);
    world.remove("a");
    EVENTUALLY(rig.state() == VSPK_STATE_MISSING);
    EVENTUALLY(rig.driver->status().state == VSPK_OUTPUT_MISSING);
    CHECK(rig.driver->device().configured && rig.driver->device().output_rate == 48000);
    sleep_seconds(1.2);
    CHECK(rig.state() == VSPK_STATE_MISSING && rig.router->status().attached);
    world.add("a", 44100, kOtherTiming);
    EVENTUALLY(is_idle(rig));
    published(rig, 44100, kOtherTiming);
    stays_closed(rig, 0);
    EVENTUALLY(rig.driver->status().state == VSPK_OUTPUT_IDLE);
    begin_use(rig);
    plays(rig, 44100, kOtherTarget);
    end_use(rig);
    EVENTUALLY(is_idle(rig));

    // The reason to play comes while it is missing: an app, or the mode.
    for (const bool by_mode : {false, true}) {
        world.remove("a");
        EVENTUALLY(rig.state() == VSPK_STATE_MISSING);
        if (by_mode) rig.router->set_mode(kAlways, {});
        else begin_use(rig);
        sleep_seconds(0.3);
        CHECK(rig.state() == VSPK_STATE_MISSING);
        world.add("a", 48000, kTiming);
        EVENTUALLY(rig.runs());
        if (by_mode) begin_use(rig);
        plays(rig);
        end_use(rig);
        if (by_mode) rig.router->set_mode(kOnDemand, {});
        EVENTUALLY(is_idle(rig));
    }
}

void audio_restarts_in_idle() {
    Rig rig(Mode{kOnDemand, 0});
    start_idle(rig);
    for (const bool same_ids : {false, true}) {
        const int opens = rig.world->open_count();
        rig.world->restart(same_ids);
        stays_closed(rig, opens);
        EVENTUALLY(is_idle(rig));
        published(rig, 48000, kTiming);
        begin_use(rig);
        plays(rig);
        end_use(rig);
        EVENTUALLY(is_idle(rig));
    }
    // The driver goes too.
    const int opens = rig.world->open_count();
    rig.world->restart();
    rig.driver->restart(0.3);
    EVENTUALLY(!rig.driver->attached());
    EVENTUALLY(rig.driver->attached());
    rig.world->set_rate("a", 44100);
    published(rig, 44100, kTiming);
    CHECK(rig.world->open_count() == opens && is_idle(rig));
    begin_use(rig);
    plays(rig, 44100);
}

void broker_dies_in_idle() {
    Rig rig(Mode{kOnDemand, 0});
    Driver &driver = *rig.driver;
    start_idle(rig);
    published(rig, 48000, kTiming);
    std::uint32_t rate = 48000;
    for (const bool changes : {false, true}) {
        const int opens = rig.world->open_count();
        rig.broker.kill();
        EVENTUALLY(!rig.router->status().attached);
        EVENTUALLY(!driver.attached());
        CHECK(rig.state() != VSPK_STATE_STOPPED);
        if (changes) {
            rate = 44100;
            rig.world->set_rate("a", rate);
            sleep_seconds(1.2);
        }
        rig.broker.start();
        const std::uint64_t back = now();
        EVENTUALLY(is_idle(rig) && driver.attached());
        published(rig, rate, kTiming);  // in the new memory
        CHECK(seconds_since(back) < 5);
        EVENTUALLY(driver.status().state == VSPK_OUTPUT_IDLE);
        EVENTUALLY(driver.clock().valid);
        CHECK(rig.world->open_count() == opens);
        begin_use(rig);
        plays(rig, rate);
        end_use(rig);
        EVENTUALLY(is_idle(rig));
    }
}

void sleeps_in_idle() {
    Rig rig(Mode{kOnDemand, 0});
    World &world = *rig.world;
    start_idle(rig);
    published(rig, 48000, kTiming);
    fall_asleep(rig);
    world.set_rate("a", 44100);
    stays_closed(rig, 0);
    CHECK(rig.state() == VSPK_STATE_STOPPED);
    CHECK(rig.driver->config().output_rate == 48000);  // "during sleep it does nothing"
    world.wake();
    EVENTUALLY(is_idle(rig));
    published(rig, 44100, kTiming);
    stays_closed(rig, 0);
    begin_use(rig);
    plays(rig, 44100);
    end_use(rig);
    EVENTUALLY(is_idle(rig));

    // An app begins to play during the sleep.
    const int opens = world.open_count();
    fall_asleep(rig);
    begin_use(rig);
    stays_closed(rig, opens);
    CHECK(rig.state() == VSPK_STATE_STOPPED);
    world.wake();
    plays(rig, 44100);
    end_use(rig);
    EVENTUALLY(is_idle(rig));

    // It can be stopped in its sleep.
    fall_asleep(rig);
    rig.router->stop();
    rig.check_stopped();
    // "Until the wake the state is stopped", also for a router that is started before it.
    CHECK(rig.router->start() == VSPK_OK);
    stays_closed(rig, world.open_count(), 0.3);
    CHECK(rig.state() == VSPK_STATE_STOPPED);
    world.wake();
    EVENTUALLY(is_idle(rig));
}

// "In idle, _set_output publishes the new output's rates and latency without starting it."
void changes_the_output_in_idle() {
    Rig rig(Mode{kOnDemand, 0});
    World &world = *rig.world;
    world.add("b", 44100, kOtherTiming);
    world.add("refused", 48000, kTiming);
    locked(rig, [](World &w) { w.refused.insert("refused"); });
    world.add("huge", 48000, kHuge);
    start_idle(rig);
    published(rig, 48000, kTiming);
    CHECK(rig.router->set_output("b") == VSPK_OK);
    published(rig, 44100, kOtherTiming);
    CHECK(is_idle(rig) && world.open_count() == 0);

    // One that does not work leaves the old one.
    const auto fails = [&](const char *uid, vspk_result expected) {
        CHECK(rig.router->set_output(uid) == expected);
        EVENTUALLY(is_idle(rig));
        published(rig, 44100, kOtherTiming);
    };
    fails("nothing", VSPK_ERROR_DEVICE_NOT_FOUND);
    fails("refused", VSPK_ERROR_DEVICE_REFUSED);
    fails("huge", VSPK_ERROR_DEVICE_REFUSED);
    stays_closed(rig, 0);
    CHECK(rig.driver->published().size() == 2);
    begin_use(rig);
    plays(rig, 44100, kOtherTarget);
    CHECK(world.opened_uid() == "b");

    // While it plays on demand, and away from one that is missing.
    CHECK(rig.router->set_output("a") == VSPK_OK);
    plays(rig);
    CHECK(world.opened_uid() == "a");
    CHECK(rig.router->set_output("nothing") == VSPK_ERROR_DEVICE_NOT_FOUND);
    plays(rig);
    CHECK(world.opened_uid() == "a");
    end_use(rig);
    EVENTUALLY(is_idle(rig));
    const int opens = world.open_count();
    world.remove("a");
    EVENTUALLY(rig.state() == VSPK_STATE_MISSING);
    CHECK(rig.router->set_output("b") == VSPK_OK);
    EVENTUALLY(is_idle(rig));
    published(rig, 44100, kOtherTiming);
    CHECK(world.open_count() == opens);
}

// "None of them runs on the control loop."
void audio_hangs_in_idle() {
    Rig rig(Mode{kOnDemand, 0});
    World &world = *rig.world;
    start_idle(rig);
    Liveness liveness(rig);
    const std::uint64_t hung = now();
    world.hung = true;
    liveness.watch(4);
    begin_use(rig);  // noticed when the answer comes
    liveness.watch(3.5);
    liveness.check();
    CHECK(world.open_count() == 0);
    EVENTUALLY(errors(rig) == 1);  // after 5 s
    {
        const std::lock_guard guard(rig.log.lock);
        for (const Event &e : rig.log.events)
            if (e.type == VSPK_ROUTER_EVENT_ERROR)
                CHECK(static_cast<double>(e.at - hung) / ticks_per_second() >= 4.9);
    }
    world.hung = false;
    const std::uint64_t answered = now();
    plays(rig);
    CHECK(seconds_since(answered) < 5);
    end_use(rig);
    EVENTUALLY(is_idle(rig));
    CHECK(errors(rig) == 1);
}

// ---- Changes while it plays on demand

void sleeps_on_demand() {
    Rig rig(Mode{kOnDemand, 2});
    World &world = *rig.world;
    start_idle(rig);
    begin_use(rig);
    plays(rig);
    int opens = world.open_count();
    fall_asleep(rig);
    stays_closed(rig, opens);
    world.wake();
    plays(rig);

    // "While system audio is unavailable (dark wake) no output is started."
    fall_asleep(rig);
    const int starts = world.start_count();
    world.available = false;
    world.wake();
    sleep_seconds(1.5);
    CHECK(world.start_count() == starts && !rig.runs());
    world.available = true;
    plays(rig);

    // "A hold time ends when the Mac falls asleep."
    end_use(rig);
    sleep_seconds(0.2);
    CHECK(world.outputs == 1);
    opens = world.open_count();
    fall_asleep(rig);
    world.wake();
    EVENTUALLY(is_idle(rig));
    stays_closed(rig, opens);

    // The app ends during the sleep.
    begin_use(rig);
    plays(rig);
    opens = world.open_count();
    fall_asleep(rig);
    end_use(rig);
    sleep_seconds(0.3);
    world.wake();
    EVENTUALLY(is_idle(rig));
    stays_closed(rig, opens);
}

void output_goes_on_demand() {
    constexpr double kHold = 0.3;
    Rig rig(Mode{kOnDemand, kHold});
    World &world = *rig.world;
    start_idle(rig);
    begin_use(rig);
    plays(rig);
    world.remove("a");
    EVENTUALLY(rig.state() == VSPK_STATE_MISSING);
    CHECK(rig.driver->device().configured);
    world.add("a", 44100, kTiming);
    const std::uint64_t back = now();
    EVENTUALLY(rig.runs() && world.sounds(1, 44100));
    CHECK(seconds_since(back) < 5);
    plays(rig, 44100);

    // The use ends while it is missing.
    world.remove("a");
    EVENTUALLY(rig.state() == VSPK_STATE_MISSING);
    end_use(rig);
    sleep_seconds(kHold + 0.7);
    CHECK(rig.state() == VSPK_STATE_MISSING);
    const int opens = world.open_count();
    world.add("a", 48000, kTiming);
    EVENTUALLY(is_idle(rig));
    published(rig, 48000, kTiming);
    stays_closed(rig, opens);
    begin_use(rig);
    plays(rig);
}

void rate_changes_on_demand() {
    Rig rig(Mode{kOnDemand, 0.5});
    start_idle(rig);
    begin_use(rig);
    plays(rig);
    rig.world->set_rate("a", 44100);
    plays(rig, 44100);
    published(rig, 44100, kTiming);
    CHECK(rig.driver->callbacks_at_config() > 0);
    CHECK(rig.router->status().output_restarts == 1);
    EVENTUALLY(restart_events(rig) == 1);
    holds(rig, end_use(rig), 0.5);
    published(rig, 44100, kTiming);

    // During the hold time.
    begin_use(rig);
    plays(rig, 44100);
    end_use(rig);
    rig.world->set_rate("a", 48000);
    published(rig, 48000, kTiming);
    EVENTUALLY(is_idle(rig));
    const int opens = rig.world->open_count();
    stays_closed(rig, opens);
    begin_use(rig);
    plays(rig);
}

void broker_dies_on_demand() {
    Rig rig(Mode{kOnDemand, 0.5});
    start_idle(rig);
    begin_use(rig);
    plays(rig);
    const int opens = rig.world->open_count();
    rig.broker.kill();
    EVENTUALLY(!rig.router->status().attached);
    CHECK(rig.state() != VSPK_STATE_STOPPED);
    rig.broker.start();
    const std::uint64_t back = now();
    EVENTUALLY(rig.driver->attached() && rig.runs() && rig.world->sounds(opens, 48000));
    CHECK(seconds_since(back) < 5);
    plays(rig);

    // The use ends while there is none.
    rig.broker.kill();
    EVENTUALLY(!rig.router->status().attached);
    end_use(rig);
    sleep_seconds(1);
    rig.broker.start();
    EVENTUALLY(rig.driver->attached() && is_idle(rig));
    published(rig, 48000, kTiming);
    begin_use(rig);
    plays(rig);
}

// Apps come and go while the output opens and closes.
void toggles() {
    for (const double delay : {0.0, 0.1}) {
        Rig rig(Mode{kOnDemand, 0});
        World &world = *rig.world;
        start_idle(rig);
        locked(rig, [&](World &w) { w.start_delay = delay; });
        std::minstd_rand random(7);
        for (const bool used : {true, false}) {
            for (int i = 0; i < 16; i++) {
                world.use(i % 2 == 0);
                const std::uint64_t begun = now();
                const double pause = static_cast<double>(random() % 250) / 1000;
                while (seconds_since(begun) < pause) {
                    CHECK(world.outputs <= 1);
                    usleep(1000);
                }
            }
            if (used) {
                begin_use(rig);
                plays(rig);
                const int opens = world.open_count();
                sleep_seconds(0.5);
                CHECK(world.open_count() == opens && rig.runs());
                end_use(rig);
            }
            EVENTUALLY(is_idle(rig));
            stays_closed(rig, world.open_count(), 0.5);
        }
        CHECK(errors(rig) == 0);
        never_restarted(rig);
    }
}

void toggles_during_a_call() {
    Rig rig(Mode{kOnDemand, 0});
    World &world = *rig.world;
    start_idle(rig);

    // A use begins while the output is just being closed.
    begin_use(rig);
    plays(rig);
    world.hang_at_stop = true;
    end_use(rig);
    EVENTUALLY(world.hanging == 1);
    CHECK(rig.state() != VSPK_STATE_IDLE);  // "the output is off", and it is not yet
    begin_use(rig);
    sleep_seconds(0.3);
    world.hung = false;
    plays(rig);
    end_use(rig);
    EVENTUALLY(is_idle(rig));

    // It ends while the output is being opened, also when another one has begun by then.
    for (const bool again : {false, true}) {
        world.hang_at_open = true;
        begin_use(rig);
        EVENTUALLY(world.hanging == 1);
        end_use(rig);
        sleep_seconds(0.3);
        if (again) begin_use(rig);
        world.hung = false;
        if (again) {
            plays(rig);
            end_use(rig);
        }
        sleep_seconds(0.3);  // the call may still open one
        EVENTUALLY(is_idle(rig));
        stays_closed(rig, world.open_count(), 0.5);
    }
    never_restarted(rig);
    CHECK(errors(rig) == 0);
}

// "A failed attempt is repeated at the next notification or after a second."
void attempts_fail_on_demand() {
    Rig rig(Mode{kOnDemand, 0});
    start_idle(rig);
    for (bool World::*const failure : {&World::open_fails, &World::start_fails}) {
        locked(rig, [&](World &w) { w.*failure = true; });
        begin_use(rig);
        sleep_seconds(1.3);
        CHECK(!rig.runs() && rig.state() != VSPK_STATE_STOPPED);
        locked(rig, [&](World &w) { w.*failure = false; });
        plays(rig);
        end_use(rig);
        EVENTUALLY(is_idle(rig));

        // The use ends before it has worked.
        locked(rig, [&](World &w) { w.*failure = true; });
        begin_use(rig);
        sleep_seconds(0.2);
        end_use(rig);
        EVENTUALLY(is_idle(rig));
        locked(rig, [&](World &w) { w.*failure = false; });
        stays_closed(rig, rig.world->open_count());
    }
}

// ---- Apps

void follows_apps() {
    constexpr double kHold = 0.6;
    Rig rig(Mode{kApps, kHold, {kPlayer}});
    World &world = *rig.world;
    CHECK(!world.watches_apps());
    world.run_apps({"com.example.Desktop", kPlayer});
    CHECK(rig.router->start() == VSPK_OK);
    EVENTUALLY(rig.runs());  // the list of the apps may come a little later
    CHECK(world.watches_apps());
    CHECK(rig.router->status().mode == kApps);
    EVENTUALLY(rig.driver->status().mode == VSPK_MODE_APPS);
    published(rig, 48000, kTiming);

    // As in always: the sound is complete, and nothing ends after it.
    const std::size_t from = world.block_count();
    const int opens = world.open_count();
    begin_use(rig);
    plays(rig);
    const Heard heard = listen(world, *rig.driver, from);
    CHECK(index_in_sound(heard.first) == Driver::kFirstWritten);
    CHECK(rig.router->status().skipped_frames == 0);
    end_use(rig);
    sleep_seconds(kHold + 0.4);
    CHECK(rig.runs() && world.open_count() == opens);

    std::uint64_t ended = now();
    world.run_apps({"com.example.Desktop"});
    holds(rig, ended, kHold);
    world.run_apps({"com.example.Desktop", kPlayer});
    EVENTUALLY(rig.runs());
    never_restarted(rig);

    // Back within the hold time.
    const int before = world.open_count();
    world.run_apps({});
    sleep_seconds(0.1);
    world.run_apps({kPlayer});
    sleep_seconds(kHold + 0.4);
    CHECK(rig.runs() && world.open_count() == before);

    ended = now();
    world.run_apps({});
    holds(rig, ended, kHold);
    rig.router->stop();
    CHECK(!world.watches_apps());
    rig.check_stopped();
}

// "Matches bundle identifiers, exactly." "Helper processes do not count."
void ignores_other_apps() {
    Rig rig(Mode{kApps, 0, {kPlayer}});
    World &world = *rig.world;
    const std::vector<std::string> others = {"com.example.Player.helper", "com.example.Player2",
                                             "com.example", "com.example.player", kOther, ""};
    world.run_apps(others);
    start_idle(rig);
    stays_closed(rig, 0, 0.5);
    world.run_apps({});
    for (const std::string &other : others) world.run_apps({other});
    stays_closed(rig, 0);
    CHECK(is_idle(rig));

    // As on demand for all others.
    next_sound_is_complete(rig);
    locked(rig, [](World &w) { w.start_delay = 0.3; });
    begin_use(rig);
    plays(rig);
    CHECK(rig.router->status().skipped_frames > 0 && rig.router->status().spare_frames < 0);
    end_use(rig);
    EVENTUALLY(is_idle(rig));

    // An empty list is the same as on demand.
    rig.router->set_mode(kApps, {});
    world.run_apps({kPlayer, ""});
    stays_closed(rig, world.open_count(), 0.5);
    begin_use(rig);
    plays(rig);
    end_use(rig);
    EVENTUALLY(is_idle(rig));
    never_restarted(rig);
}

void apps_and_sounds() {
    constexpr double kHold = 0.4;
    Rig rig(Mode{kApps, kHold, {kPlayer, kOther}});
    World &world = *rig.world;
    start_idle(rig);
    world.run_apps({kPlayer});
    EVENTUALLY(rig.runs());
    begin_use(rig);
    plays(rig);
    EVENTUALLY(rig.router->status().placements == 1);
    {
        const Undisturbed sound(rig);
        world.run_apps({});
        sleep_seconds(kHold + 0.4);
        world.run_apps({kPlayer});
        sleep_seconds(0.2);
        world.run_apps({});
        sleep_seconds(kHold + 0.4);
        sound.check();
    }
    holds(rig, end_use(rig), kHold);

    // One of two listed ones is enough.
    world.run_apps({kPlayer, kOther});
    EVENTUALLY(rig.runs());
    const int opens = world.open_count();
    world.run_apps({kOther});
    sleep_seconds(kHold + 0.4);
    CHECK(rig.runs() && world.open_count() == opens);

    // Another list: the running app is in it no more, and then it is.
    std::uint64_t ended = now();
    rig.router->set_mode(kApps, {kPlayer});
    holds(rig, ended, kHold);
    rig.router->set_mode(kApps, {kPlayer, kOther});
    EVENTUALLY(rig.runs());
    never_restarted(rig);
}

// "Only in this mode does the router look at apps at all."
void watches_apps_only_then() {
    Rig rig(Mode{kAlways, 0});
    World &world = *rig.world;
    CHECK(rig.router->start() == VSPK_OK);
    CHECK(!world.watches_apps());
    rig.router->set_mode(kOnDemand, {kPlayer});  // the list is ignored
    world.run_apps({kPlayer});
    EVENTUALLY(is_idle(rig));
    CHECK(!world.watches_apps());
    for (int i = 0; i < 2; i++) {
        rig.router->set_mode(kApps, {kPlayer});
        EVENTUALLY(world.watches_apps() && rig.runs());
        rig.router->set_mode(i == 0 ? kOnDemand : kAlways, {});
        EVENTUALLY(!world.watches_apps());
    }
    rig.router->stop();
    rig.router->set_mode(kApps, {kPlayer});
    sleep_seconds(0.3);
    CHECK(!world.watches_apps() && world.outputs == 0);
    CHECK(rig.router->start() == VSPK_OK);
    EVENTUALLY(rig.runs());
    CHECK(world.watches_apps());
    rig.destroy();
    CHECK(!world.watches_apps());
}

void apps_and_sleep() {
    Rig rig(Mode{kApps, 0.3, {kPlayer}});
    World &world = *rig.world;
    world.run_apps({kPlayer});
    CHECK(rig.router->start() == VSPK_OK);
    EVENTUALLY(rig.runs());
    int opens = world.open_count();
    fall_asleep(rig);
    stays_closed(rig, opens);
    world.wake();
    EVENTUALLY(rig.runs());

    // It ends in the sleep.
    fall_asleep(rig);
    opens = world.open_count();
    world.run_apps({});
    sleep_seconds(0.2);
    world.wake();
    EVENTUALLY(is_idle(rig));
    stays_closed(rig, opens);

    // It starts in the sleep.
    fall_asleep(rig);
    world.run_apps({kPlayer});
    stays_closed(rig, opens);
    CHECK(rig.state() == VSPK_STATE_STOPPED);
    world.wake();
    EVENTUALLY(rig.runs());

    // The output is missing meanwhile.
    world.remove("a");
    EVENTUALLY(rig.state() == VSPK_STATE_MISSING);
    world.add("a", 48000, kTiming);
    EVENTUALLY(rig.runs());
    begin_use(rig);
    plays(rig);
}

// ---- Settings at run time

struct Setting {
    vspk_mode mode;
    std::vector<std::string> apps;
};

// "Mode, app list and hold time can be changed at any time, without interrupting a running sound."
void changes_modes_during_a_sound() {
    Rig rig(Mode{kAlways, 0});
    rig.world->run_apps({kPlayer});
    CHECK(rig.router->start() == VSPK_OK);
    CHECK(rig.runs());
    begin_use(rig);
    plays(rig);
    EVENTUALLY(rig.router->status().placements == 1);
    const Undisturbed sound(rig);
    const std::vector<Setting> settings = {
        {kOnDemand, {}},     {kApps, {kPlayer}}, {kAlways, {}}, {kApps, {kOther}},
        {kApps, {kPlayer}},  {kOnDemand, {}},    {kAlways, {}}, {kOnDemand, {}},
        {kApps, {}},         {kOnDemand, {}}};
    for (const Setting &setting : settings) {
        rig.router->set_mode(setting.mode, setting.apps);
        CHECK(rig.router->status().mode == setting.mode);
        sleep_seconds(shortest_hold(kTiming) + 0.15);
        rig.router->set_hold(0);
    }
    EVENTUALLY(rig.driver->status().mode == VSPK_MODE_ON_DEMAND);
    sound.check();
    CHECK(rig.driver->published().size() == 1);
    holds(rig, end_use(rig), shortest_hold(kTiming));
    never_restarted(rig);
}

void changes_modes_without_a_sound() {
    constexpr double kHold = 0.6;
    Rig rig(Mode{kAlways, kHold});
    World &world = *rig.world;
    world.run_apps({kPlayer});
    CHECK(rig.router->start() == VSPK_OK);
    CHECK(rig.runs());
    sleep_seconds(kHold);

    // "This holds for every way a reason can end, also for a change of the mode."
    const auto off = [&](const Setting &setting) {
        const std::uint64_t changed = now();
        rig.router->set_mode(setting.mode, setting.apps);
        holds(rig, changed, kHold);
        EVENTUALLY(rig.driver->status().mode == static_cast<std::uint32_t>(setting.mode));
    };
    const auto on = [&](const Setting &setting) {
        rig.router->set_mode(setting.mode, setting.apps);
        EVENTUALLY(rig.runs());
    };
    off({kOnDemand, {}});
    on({kAlways, {}});
    off({kApps, {kOther}});
    on({kApps, {kPlayer}});
    off({kOnDemand, {}});
    on({kApps, {kPlayer}});

    // From one reason to the next, and back within the hold time: the same output.
    const int opens = world.open_count();
    on({kAlways, {}});
    on({kApps, {kPlayer}});
    rig.router->set_mode(kOnDemand, {});
    sleep_seconds(0.1);
    rig.router->set_mode(kAlways, {});
    sleep_seconds(kHold + 0.4);
    CHECK(rig.runs() && world.open_count() == opens);
    off({kOnDemand, {}});
    never_restarted(rig);
}

// "A new hold time also applies to one that is running, counted from its beginning."
void changes_the_hold_time() {
    Rig rig(Mode{kOnDemand, 30});
    start_idle(rig);
    const auto begin = [&] {
        begin_use(rig);
        plays(rig);
        return end_use(rig);
    };
    // Shorter, but not over: if it were counted from the change, it would end after 3.7 s.
    std::uint64_t ended = begin();
    sleep_seconds(1.7);
    CHECK(rig.world->outputs == 1);
    rig.router->set_hold(2);
    holds(rig, ended, 2);

    // Shorter than what has passed already.
    rig.router->set_hold(30);
    begin();
    sleep_seconds(1);
    CHECK(rig.world->outputs == 1);
    const std::uint64_t changed = now();
    rig.router->set_hold(0.5);
    CHECK(closes_after(rig, changed) < kLate);
    EVENTUALLY(is_idle(rig));

    // Longer.
    rig.router->set_hold(1);
    ended = begin();
    sleep_seconds(0.2);
    rig.router->set_hold(1.8);
    holds(rig, ended, 1.8);

    // 0 is not less than a sound needs to end.
    rig.router->set_hold(30);
    ended = begin();
    rig.router->set_hold(0);
    holds(rig, ended, shortest_hold(kTiming));

    // It does nothing to a sound that plays.
    begin_use(rig);
    plays(rig);
    rig.router->set_hold(0.3);
    const Undisturbed sound(rig);
    sleep_seconds(0.8);
    sound.check();
    holds(rig, end_use(rig), 0.3);
}

void changes_modes_while_stopped() {
    Rig rig(Mode{kAlways, 5});
    rig.router->set_mode(kOnDemand, {});
    rig.router->set_hold(0);
    CHECK(rig.state() == VSPK_STATE_STOPPED && rig.router->status().mode == kOnDemand);
    CHECK(rig.world->outputs == 0);
    start_idle(rig);
    next_sound_is_complete(rig);
    rig.router->stop();
    rig.router->set_mode(kAlways, {});
    CHECK(rig.router->status().mode == kAlways);
    rig.check_stopped();
    CHECK(rig.router->start() == VSPK_OK);
    CHECK(rig.runs());
    rig.router->stop();
    // The settings of the last run hold for the next one.
    rig.router->set_mode(kOnDemand, {});
    const int opens = rig.world->open_count();
    CHECK(rig.router->start() == VSPK_OK);
    CHECK(is_idle(rig) && rig.world->open_count() == opens);
    // Stopped during a hold time.
    rig.router->set_hold(0.5);
    begin_use(rig);
    plays(rig);
    end_use(rig);
    rig.router->stop();
    rig.check_stopped();
    sleep_seconds(0.8);
    rig.check_stopped();
}

void changes_modes_from_callbacks() {
    Rig rig(Mode{kOnDemand, 0});
    vspk::Router *const router = rig.router.get();
    std::atomic<int> changes{0};
    rig.log.on_event = [&](const Event &event) {
        if (event.type != VSPK_ROUTER_EVENT_STATE || changes == 6) return;
        if (event.status.state == VSPK_STATE_IDLE) {
            router->set_mode(kAlways, {});
            CHECK(router->status().mode == kAlways);
            changes++;
        } else if (event.status.state == VSPK_STATE_RUNNING) {
            router->set_mode(kOnDemand, {});
            router->set_hold(0);
            changes++;
        }
    };
    rig.log.on_audio = [&] { router->set_hold(0); };
    CHECK(rig.router->start() == VSPK_OK);
    EVENTUALLY(changes == 6);
    EVENTUALLY(is_idle(rig));
    CHECK(rig.world->open_count() == 3);
    never_restarted(rig);
}

void changes_from_several_threads() {
    Rig rig(Mode{kOnDemand, 0});
    World &world = *rig.world;
    world.add("b", 48000, kOtherTiming);
    start_idle(rig);
    std::atomic<bool> quit{false};
    std::vector<std::thread> threads;
    const auto repeat = [&](std::function<void(int)> step) {
        threads.emplace_back([&quit, step = std::move(step)] {
            for (int i = 0; !quit; i++) step(i);
        });
    };
    for (int t = 0; t < 2; t++) {
        repeat([&rig, t](int i) {
            const vspk_mode modes[] = {kAlways, kOnDemand, kApps};
            rig.router->set_mode(modes[(i + t) % 3], {kPlayer});
            usleep(static_cast<useconds_t>(7000 * (t + 1)));
        });
        repeat([&rig](int i) {
            rig.router->set_hold(i % 2 == 0 ? 0 : 0.2);
            (void)rig.router->status();
            usleep(3000);
        });
    }
    repeat([&world](int i) {
        world.use(i % 2 == 0);
        usleep(60000);
        if (i % 3 == 0) world.run_apps({kPlayer});
        else world.run_apps({});
    });
    repeat([&rig](int i) {
        CHECK(rig.router->set_output(i % 2 == 0 ? "b" : "a") == VSPK_OK);
        usleep(100000);
    });
    sleep_seconds(2);
    quit = true;
    for (std::thread &thread : threads) thread.join();

    // What was set last counts.
    world.use(false);
    world.run_apps({});
    CHECK(rig.router->set_output("a") == VSPK_OK);
    rig.router->set_hold(0);
    rig.router->set_mode(kApps, {kPlayer});
    EVENTUALLY(is_idle(rig));
    world.run_apps({kPlayer});
    EVENTUALLY(rig.runs());
    rig.router->set_mode(kOnDemand, {});
    EVENTUALLY(is_idle(rig));
    published(rig, 48000, kTiming);
    begin_use(rig);
    plays(rig);
    CHECK(world.opened_uid() == "a" && errors(rig) == 0);
}

const std::vector<List> kLists = {
    {"on_demand", {{"start_idle", starts_idle}, {"start_fails", fails_to_start}}},
    {"on_demand", {{"notifications", reacts_to_notifications},
                   {"no_notifications", works_without_notifications}}},
    {"on_demand", {{"hold", keeps_the_hold_time}, {"end", plays_the_end},
                   {"start_in_use", starts_in_use}}},
    {"on_demand", {{"slow_start", starts_slowly}, {"ended_sounds", ignores_ended_sounds}}},
    {"idle", {{"idle_rate", rate_changes_in_idle}, {"idle_request", client_asks_in_idle},
              {"idle_offsets", loads_offsets_in_idle}}},
    {"idle", {{"idle_timing", timing_changes_in_idle},
              {"idle_open_latency", latency_differs_when_open}}},
    {"idle", {{"idle_missing", output_returns_in_idle}, {"idle_audio", audio_restarts_in_idle}}},
    {"idle", {{"idle_broker", broker_dies_in_idle}, {"idle_sleep", sleeps_in_idle}}},
    {"idle", {{"idle_never_fits", timing_never_fits},
              {"idle_set_output", changes_the_output_in_idle}}},
    {"playing", {{"idle_hang", audio_hangs_in_idle}, {"sleep", sleeps_on_demand}}},
    {"playing", {{"missing", output_goes_on_demand}, {"rate", rate_changes_on_demand},
                 {"broker", broker_dies_on_demand}}},
    {"playing", {{"toggle", toggles}, {"toggle_in_call", toggles_during_a_call}}},
    {"playing", {{"attempts_fail", attempts_fail_on_demand}, {"apps_sleep", apps_and_sleep}}},
    {"apps", {{"apps", follows_apps}, {"apps_other", ignores_other_apps}}},
    {"apps", {{"apps_sound", apps_and_sounds}, {"apps_watch", watches_apps_only_then}}},
    {"settings", {{"mode_sound", changes_modes_during_a_sound},
                  {"mode_silent", changes_modes_without_a_sound}}},
    {"settings", {{"set_hold", changes_the_hold_time}}},
    {"settings", {{"mode_stopped", changes_modes_while_stopped},
                  {"mode_callbacks", changes_modes_from_callbacks},
                  {"mode_threads", changes_from_several_threads}}},
};

}  // namespace

int main(int argc, char **argv) { return run_scenarios(argc, argv, kLists); }
