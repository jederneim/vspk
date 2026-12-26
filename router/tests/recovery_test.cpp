// SPDX-License-Identifier: BSL-1.0
//
// Rate changes and recovery, written from the specification (docs/SPEC.md 3.2, 5.1, 5.4, 5.6, 8,
// 9): the whole Router in the world of fakes.h.
//
//   recovery_test TEST_BROKER [SCENARIO or GROUP]
//   recovery_test --router SERVICE    a router in a process of its own, until its input ends
#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "rig.h"

namespace {

using namespace fake;
using Signal = Driver::Signal;

std::string own_path;

// Measures the time from the end of a cause until a new output plays the sound (SPEC 9).
class Recovery {
public:
    // To be made before the cause begins.
    explicit Recovery(Rig &rig) : rig_(rig), opens_(rig.world->open_count()) {}

    void cause_ended() { ended_ = now(); }

    void plays(const char *after, std::uint32_t rate = 48000) {
        const auto done = [&] {
            return rig_.runs() && rig_.router->status().sample_rate == rate &&
                   rig_.driver->config().output_rate == rate &&
                   rig_.world->sounds(opens_, rate);
        };
        EVENTUALLY(done());
        const double seconds = seconds_since(ended_);
        std::printf("     %.2f s after %s\n", seconds, after);
        CHECK(seconds < 5);
        rig_.check_sound();
        CHECK(rig_.runs());
    }

private:
    Rig &rig_;
    const int opens_;
    std::uint64_t ended_ = now();
};

// That the router's loop goes on: status() answers at once, the clock request stays fresh and
// status events come every second.
class Liveness {
public:
    explicit Liveness(Rig &rig) : rig_(rig) { rig_.driver->clear_clock(); }

    void watch(double seconds) {
        const std::uint64_t begun = now();
        while (seconds_since(begun) < seconds) look();
    }
    void look() {
        const std::uint64_t asked = now();
        (void)rig_.router->status();
        slowest_ = std::max(slowest_, seconds_since(asked));
        usleep(5000);
    }
    void check_status() const { CHECK(slowest_ < 0.5); }
    void check(bool with_clock = true) {
        check_status();
        std::vector<std::uint64_t> times = {begun_};
        {
            const std::lock_guard guard(rig_.log.lock);
            for (const Event &e : rig_.log.events)
                if (e.type == VSPK_ROUTER_EVENT_STATUS && e.at > begun_) times.push_back(e.at);
        }
        times.push_back(now());
        for (std::size_t i = 1; i < times.size(); i++)
            CHECK(static_cast<double>(times[i] - times[i - 1]) / ticks_per_second() < 2.5);
        const double seconds = seconds_since(begun_);
        CHECK(static_cast<double>(times.size() - 2) > seconds - 2.5);
        CHECK(static_cast<double>(times.size() - 2) < seconds + 2.5);
        if (!with_clock) return;
        const Driver::Clock clock = rig_.driver->clock();
        CHECK(clock.valid && clock.max_age < 2.5);
        CHECK(clock.refreshes > seconds - 2.5);
    }

private:
    Rig &rig_;
    const std::uint64_t begun_ = now();
    double slowest_ = 0;
};

void start_with_sound(Rig &rig) {
    CHECK(rig.router->start() == VSPK_OK);
    CHECK(rig.runs());
    rig.driver->play(Signal::kNumbers);
    rig.check_sound();
}

// The time of the first error after `since`, in seconds from then.
double error_after(Rig &rig, std::uint64_t since) {
    const std::lock_guard guard(rig.log.lock);
    for (const Event &e : rig.log.events)
        if (e.type == VSPK_ROUTER_EVENT_ERROR && e.at >= since)
            return static_cast<double>(e.at - since) / ticks_per_second();
    return INFINITY;
}

int errors(Rig &rig) { return rig.log.count(VSPK_ROUTER_EVENT_ERROR); }

template <typename Change>
void locked(Rig &rig, Change change) {
    const std::lock_guard guard(rig.world->lock);
    change(*rig.world);
}

// ---- The router goes

// Another router joins the running sound; the virtual device was there all the time.
void router_stops() {
    Rig rig;
    Driver &driver = *rig.driver;
    start_with_sound(rig);
    EVENTUALLY(driver.clock().valid);

    rig.router->stop();
    const std::uint64_t stopped = now();
    rig.check_stopped();
    CHECK(driver.device().configured);
    // The driver goes back to the nominal rate when the request is 3 s old.
    EVENTUALLY(!driver.clock().valid);
    CHECK(seconds_since(stopped) < 4.5);
    CHECK(driver.device().configured && driver.device().output_rate == 48000);

    rig.destroy();
    Recovery recovery(rig);
    rig.make();
    const std::uint64_t starting = now();
    CHECK(rig.router->start() == VSPK_OK);
    CHECK(seconds_since(starting) < 2);
    recovery.plays("start of another router");
    EVENTUALLY(driver.clock().valid);
    const vspk_status s = rig.router->status();
    CHECK(s.late_frames == 0 && s.lost_frames == 0 && s.start_number == driver.start_number());
}

void router_crashes() {
    Rig rig;
    Driver &driver = *rig.driver;
    Process other;
    other.start({own_path, "--router", rig.broker.service});
    EVENTUALLY(driver.notified_config().configured && driver.has_router());
    driver.play(Signal::kNumbers);
    EVENTUALLY(driver.clock().valid);
    CHECK(rig.router->start() == VSPK_ERROR_BUSY);

    Recovery recovery(rig);
    other.kill();
    recovery.cause_ended();
    EVENTUALLY(!driver.has_router());
    CHECK(driver.device().configured && driver.device().output_rate == 48000);
    CHECK(rig.router->start() == VSPK_OK);
    recovery.plays("crash of the router");
    EVENTUALLY(driver.clock().valid);
    CHECK(rig.router->status().late_frames == 0 && rig.router->status().lost_frames == 0);
}

// ---- The broker goes

void broker_dies() {
    Rig rig;
    start_with_sound(rig);

    Recovery at_once(rig);
    rig.broker.kill();
    rig.broker.start();
    at_once.cause_ended();
    EVENTUALLY(rig.driver->attached() && rig.driver->has_router());
    at_once.plays("restart of the broker");

    // For some seconds, in which the rate changes.
    Recovery away(rig);
    rig.broker.kill();
    EVENTUALLY(!rig.router->status().attached);
    CHECK(rig.state() != VSPK_STATE_STOPPED);
    sleep_seconds(1);
    rig.world->set_rate("a", 44100);
    sleep_seconds(2.5);
    CHECK(rig.state() != VSPK_STATE_STOPPED && !rig.router->status().attached);
    rig.broker.start();
    away.cause_ended();
    away.plays("return of the broker", 44100);
    EVENTUALLY(rig.driver->clock().valid);
}

void broker_dies_without_output() {
    Rig rig;
    Driver &driver = *rig.driver;
    start_with_sound(rig);
    rig.world->remove("a");
    EVENTUALLY(rig.state() == VSPK_STATE_MISSING);

    rig.broker.kill();
    EVENTUALLY(!rig.router->status().attached);
    sleep_seconds(1);
    rig.broker.start();
    const std::uint64_t back = now();
    EVENTUALLY(rig.router->status().attached && driver.attached());
    CHECK(seconds_since(back) < 5);
    EVENTUALLY(driver.status().state == VSPK_OUTPUT_MISSING);
    CHECK(rig.state() == VSPK_STATE_MISSING);
    // The virtual device stays.
    CHECK(driver.device().configured && driver.device().output_rate == 48000);
    EVENTUALLY(driver.clock().valid);

    Recovery recovery(rig);
    rig.world->add("a", 48000, kTiming);
    recovery.cause_ended();
    recovery.plays("return of the output to a new broker");

    // Both return together.
    Recovery both(rig);
    rig.world->remove("a");
    EVENTUALLY(rig.state() == VSPK_STATE_MISSING);
    rig.broker.kill();
    EVENTUALLY(!rig.router->status().attached);
    rig.world->add("a", 44100, kTiming);
    rig.broker.start();
    both.cause_ended();
    both.plays("return of output and broker", 44100);
}

void other_protocol() {
    Rig rig;
    Driver &driver = *rig.driver;
    rig.broker.kill();
    rig.broker.start(true);
    vspk_attachment none;
    EVENTUALLY(vspk_client_attach(rig.broker.service.c_str(), VSPK_ROLE_ROUTER, 2000, &none) ==
               VSPK_REFUSED_VERSION);
    CHECK(none.broker_version == VSPK_PROTOCOL_VERSION + 1);
    CHECK(rig.router->start() == VSPK_ERROR_REFUSED);
    CHECK(rig.state() == VSPK_STATE_STOPPED && !rig.router->status().attached);
    CHECK(rig.world->outputs == 0 && rig.world->threads == 0);
    CHECK(!driver.attached());
    rig.broker.kill();
    rig.broker.start();
    EVENTUALLY(driver.attached());
    start_with_sound(rig);

    Recovery recovery(rig);
    rig.broker.kill();
    rig.broker.start(true);
    EVENTUALLY(!rig.router->status().attached);
    Liveness liveness(rig);
    liveness.watch(3.5);
    liveness.check(false);
    CHECK(!rig.router->status().attached && rig.state() != VSPK_STATE_STOPPED);
    CHECK(!driver.attached());
    rig.broker.kill();
    rig.broker.start();
    recovery.cause_ended();
    recovery.plays("return of a broker that fits");
}

// ---- The audio system restarts

void audio_restarts() {
    Rig rig;
    Driver &driver = *rig.driver;
    start_with_sound(rig);
    for (const bool same_ids : {false, true}) {
        const std::uint64_t restarts = rig.router->status().output_restarts;
        const int events = rig.log.count(VSPK_ROUTER_EVENT_RESTARTED);
        Recovery recovery(rig);
        rig.world->restart(same_ids);
        recovery.cause_ended();
        recovery.plays(same_ids ? "restart of the audio system, same IDs"
                                : "restart of the audio system, other IDs");
        CHECK(rig.router->status().output_restarts == restarts + 1);
        EVENTUALLY(rig.log.count(VSPK_ROUTER_EVENT_RESTARTED) == events + 1);
    }

    // The driver goes too, and devices take a while to come back.
    Recovery recovery(rig);
    rig.world->remove("a");
    rig.world->restart();
    driver.restart(1);
    EVENTUALLY(rig.state() == VSPK_STATE_MISSING);
    EVENTUALLY(!driver.attached());
    EVENTUALLY(driver.attached());
    rig.world->add("a", 44100, kTiming);
    recovery.cause_ended();
    recovery.plays("restart of the audio system with the driver", 44100);

    // The listeners have moved to the new device.
    Recovery moved(rig);
    rig.world->set_rate("a", 48000);
    moved.cause_ended();
    moved.plays("change of the rate after a restart");
}

// ---- The output goes

void output_returns() {
    Rig rig;
    Driver &driver = *rig.driver;
    start_with_sound(rig);
    for (const std::uint32_t rate : {48000u, 44100u, 48000u}) {
        const std::uint32_t old_rate = driver.config().output_rate;
        Recovery recovery(rig);
        rig.world->remove("a");
        EVENTUALLY(rig.state() == VSPK_STATE_MISSING);
        sleep_seconds(0.3);
        CHECK(rig.router->status().attached);
        CHECK(driver.device().configured && driver.device().output_rate == old_rate);
        rig.world->add("a", rate, kTiming);
        recovery.cause_ended();
        recovery.plays("return of the output", rate);
    }

    // Before the router can have noticed that it was gone.
    Recovery recovery(rig);
    rig.world->remove("a");
    rig.world->add("a", 44100, kTiming);
    recovery.cause_ended();
    recovery.plays("short absence of the output", 44100);
}

void output_changes_during_sleep() {
    Rig rig;
    start_with_sound(rig);
    const auto fall_asleep = [&] {
        const long token = rig.world->sleep();
        EVENTUALLY(rig.world->may_sleep(token));
        EVENTUALLY(rig.state() == VSPK_STATE_STOPPED);
    };

    // Removed, still missing after the wake.
    Recovery recovery(rig);
    fall_asleep();
    const int opens = rig.world->open_count();
    rig.world->remove("a");
    sleep_seconds(1.5);
    CHECK(rig.state() == VSPK_STATE_STOPPED);
    rig.world->wake();
    EVENTUALLY(rig.state() == VSPK_STATE_MISSING);
    CHECK(rig.world->open_count() == opens);
    CHECK(rig.driver->device().configured);
    rig.world->add("a", 44100, kTiming);
    recovery.cause_ended();
    recovery.plays("return after the wake", 44100);

    // Removed and returned.
    Recovery replugged(rig);
    fall_asleep();
    rig.world->remove("a");
    sleep_seconds(0.3);
    rig.world->add("a", 48000, kTiming);
    sleep_seconds(1.5);
    CHECK(rig.state() == VSPK_STATE_STOPPED);
    CHECK(rig.world->open_count() == opens + 1);
    rig.world->wake();
    replugged.cause_ended();
    replugged.plays("wake with a returned output");

    // Missing before the sleep: there is nothing to close.
    Recovery missing(rig);
    rig.world->remove("a");
    EVENTUALLY(rig.state() == VSPK_STATE_MISSING);
    fall_asleep();
    rig.world->add("a", 48000, kTiming);
    sleep_seconds(1.5);
    CHECK(rig.state() == VSPK_STATE_STOPPED);
    CHECK(rig.world->open_count() == opens + 2);
    rig.world->wake();
    missing.cause_ended();
    missing.plays("wake with an output that was missing");
}

// ---- The rate changes

void rate_changes() {
    Rig rig;
    Driver &driver = *rig.driver;
    World &world = *rig.world;
    CHECK(rig.router->start() == VSPK_OK);

    // Idle.
    for (const std::uint32_t rate : {44100u, 48000u, 96000u, 48000u}) {
        const std::uint64_t changed = now();
        world.set_rate("a", rate);
        EVENTUALLY(rig.runs() && driver.notified_config().output_rate == rate);
        CHECK(seconds_since(changed) < 5);
        CHECK(rig.router->status().sample_rate == rate);
        CHECK(rig.router->status().target_latency_frames == kTarget);
        CHECK(driver.config().latency_frames == kTarget + kTiming.latency);
        CHECK(driver.callbacks_at_config() > 0);
    }
    // The next sound is complete.
    const std::size_t from = world.block_count();
    driver.play(Signal::kNumbers);
    EVENTUALLY(listen(world, driver, from).frames > 10000);
    const Heard heard = listen(world, driver, from);
    CHECK(heard.first == Driver::kFirstWritten && heard.jumps == 0);
    CHECK(rig.router->status().late_frames == 0 && rig.router->status().lost_frames == 0);

    // During a sound.
    for (const std::uint32_t rate : {44100u, 48000u}) {
        const std::uint64_t restarts = rig.router->status().output_restarts;
        Recovery recovery(rig);
        world.set_rate("a", rate);
        recovery.cause_ended();
        recovery.plays("change of the rate", rate);
        CHECK(rig.router->status().output_restarts == restarts + 1);
        CHECK(driver.callbacks_at_config() > 0);
    }

    // In quick succession, also while the output starts.
    for (const double delay : {0.0, 0.2}) {
        locked(rig, [&](World &w) { w.start_delay = delay; });
        Recovery recovery(rig);
        for (const std::uint32_t rate : {44100u, 96000u, 48000u, 96000u, 44100u}) {
            world.set_rate("a", rate);
            sleep_seconds(0.05);
        }
        recovery.cause_ended();
        recovery.plays("several changes of the rate", 44100);
        world.set_rate("a", 48000);
        usleep(1000);
        world.set_rate("a", 44100);
        sleep_seconds(1);
        EVENTUALLY(rig.runs());
        CHECK(rig.router->status().sample_rate == 44100 && driver.config().output_rate == 44100);
        rig.check_sound();
    }
}

// Frames of the sound at another rate than that of the output that played them.
std::uint64_t frames_at_wrong_rate(Rig &rig, std::size_t from_block) {
    std::uint64_t wrong = 0;
    const std::lock_guard guard(rig.world->lock);
    for (std::size_t b = from_block; b < rig.world->blocks.size(); b++) {
        const Block &block = rig.world->blocks[b];
        for (std::uint32_t f = 0; f < block.frames; f++) {
            const float *const frame = &rig.world->samples[block.at + std::size_t{f} * 2];
            const std::int64_t number = decode(2 * frame[0], 2 * frame[1]);
            if (number < 0) continue;
            double per_frame = 0;
            (void)rig.driver->presented(number, &per_frame);
            wrong += std::fabs(per_frame * block.rate / ticks_per_second() - 1) > 0.001;
        }
    }
    return wrong;
}

// The rate is published when the output plays at it, not before; until the virtual device has
// followed there is silence.
void rate_is_published_late() {
    Rig rig;
    Driver &driver = *rig.driver;
    start_with_sound(rig);
    driver.set_follow_delay(0.7);
    std::uint32_t old_rate = 48000;
    for (const std::uint32_t rate : {44100u, 48000u}) {
        locked(rig, [](World &w) { w.start_delay = 1; });
        const int opens = rig.world->open_count();
        const std::size_t from = rig.world->block_count();
        Recovery recovery(rig);
        rig.world->set_rate("a", rate);
        recovery.cause_ended();
        EVENTUALLY(rig.world->open_count() > opens);
        while (rig.world->output_callbacks == 0) {
            const std::uint32_t published = driver.config().output_rate;
            CHECK(published == old_rate || rig.world->output_callbacks > 0);
            usleep(2000);
        }
        EVENTUALLY(driver.notified_config().output_rate == rate);
        CHECK(driver.callbacks_at_config() > 0);
        CHECK(driver.rate() == old_rate);
        recovery.plays("change of the rate, slow output and driver", rate);
        CHECK(frames_at_wrong_rate(rig, from) == 0);
        old_rate = rate;
    }
}

void client_asks_for_a_rate() {
    Rig rig;
    Driver &driver = *rig.driver;
    World &world = *rig.world;
    using Rates = std::vector<std::uint32_t>;
    start_with_sound(rig);
    CHECK(world.rates_asked().empty());

    Recovery accepted(rig);
    driver.request_rate(44100);
    accepted.cause_ended();
    accepted.plays("request for a rate", 44100);
    CHECK(world.rates_asked() == Rates{44100});

    // Whatever is not done leaves everything as it is.
    const auto stays = [&] {
        const int opens = world.open_count();
        const std::uint64_t restarts = rig.router->status().output_restarts;
        return [&rig, &world, &driver, opens, restarts] {
            CHECK(rig.runs() && world.open_count() == opens);
            CHECK(rig.router->status().output_restarts == restarts);
            CHECK(rig.router->status().sample_rate == 44100);
            CHECK(driver.config().output_rate == 44100);
            rig.check_sound();
        };
    };
    {
        const auto check = stays();
        locked(rig, [](World &w) { w.refused_rates.insert(96000); });
        const std::uint64_t asked = now();
        driver.request_rate(96000);
        EVENTUALLY(error_after(rig, asked) < INFINITY);
        CHECK(world.rates_asked() == (Rates{44100, 96000}));
        sleep_seconds(1.2);
        check();
        CHECK(world.rates_asked() == (Rates{44100, 96000}));  // not tried again
    }
    {
        const auto check = stays();
        driver.request_rate(88200);
        sleep_seconds(1.5);
        check();
        CHECK(world.rates_asked() == (Rates{44100, 96000}));
    }

    // Not applied later: while the output is missing, and while no router runs.
    Recovery returned(rig);
    world.remove("a");
    EVENTUALLY(rig.state() == VSPK_STATE_MISSING);
    driver.request_rate(48000);
    sleep_seconds(1.2);
    world.add("a", 44100, kTiming);
    returned.cause_ended();
    returned.plays("return of the output", 44100);
    sleep_seconds(1.2);
    stays()();
    CHECK(world.rates_asked() == (Rates{44100, 96000}));

    rig.router->stop();
    EVENTUALLY(!driver.has_router());
    driver.request_rate(48000);
    CHECK(rig.router->start() == VSPK_OK);
    sleep_seconds(1.2);
    stays()();
    CHECK(world.rates_asked() == (Rates{44100, 96000}));

    // One that comes now is.
    Recovery again(rig);
    driver.request_rate(48000);
    again.cause_ended();
    again.plays("another request for a rate");
    CHECK(world.rates_asked() == (Rates{44100, 96000, 48000}));
}

// The last request wins, also if it is for the rate that the output still has.
void client_changes_its_mind() {
    Rig rig;
    World &world = *rig.world;
    start_with_sound(rig);
    locked(rig, [](World &w) { w.rate_delay = 0.6; });
    for (const bool wait : {true, false}) {
        const std::size_t asked = world.rates_asked().size();
        rig.driver->request_rate(44100);
        if (wait) EVENTUALLY(world.rates_asked().size() > asked);
        rig.driver->request_rate(48000);
        sleep_seconds(3);
        EVENTUALLY(rig.runs());
        CHECK(rig.router->status().sample_rate == 48000);
        CHECK(rig.driver->config().output_rate == 48000);
        rig.check_sound();
    }
    CHECK(errors(rig) == 0);
}

// Applied once the output is open; dropped if it comes in the sleep.
void client_asks_during_a_rebuild() {
    Rig rig;
    World &world = *rig.world;
    start_with_sound(rig);
    Recovery rebuilt(rig);
    world.hang_at_open = true;
    world.restart();
    EVENTUALLY(world.hanging == 1);
    rig.driver->request_rate(44100);
    sleep_seconds(0.5);
    world.hung = false;
    rebuilt.cause_ended();
    rebuilt.plays("a rebuild with a request", 44100);
    CHECK(world.rates_asked() == std::vector<std::uint32_t>{44100});

    Recovery woken(rig);
    const long token = world.sleep();
    EVENTUALLY(world.may_sleep(token));
    rig.driver->request_rate(48000);
    sleep_seconds(1.2);
    world.wake();
    woken.cause_ended();
    woken.plays("wake after a request", 44100);
    sleep_seconds(1.2);
    CHECK(rig.router->status().sample_rate == 44100 && world.rates_asked().size() == 1);
}

class FakeOffsets final : public vspk::OffsetStore {
public:
    using Offsets = std::map<std::pair<std::string, std::uint32_t>, double>;
    explicit FakeOffsets(Offsets offsets) : offsets_(std::move(offsets)) {}
    std::optional<double> load(const std::string &uid, std::uint32_t rate) noexcept override {
        const auto found = offsets_.find({uid, rate});
        if (found == offsets_.end()) return std::nullopt;
        return found->second;
    }
    void save(const std::string &, std::uint32_t, double) noexcept override {}

private:
    const Offsets offsets_;
};

void loads_offsets() {
    Rig rig(true, true,
            std::make_unique<FakeOffsets>(FakeOffsets::Offsets{{{"a", 48000}, 120},
                                                               {{"a", 44100}, -80},
                                                               {{"b", 48000}, 40}}));
    // Without a sound there is no correction: the request is the offset alone.
    const auto uses = [&](std::uint32_t rate, double ppm) {
        EVENTUALLY(rig.runs() && rig.router->status().sample_rate == rate);
        EVENTUALLY(rig.driver->notified_config().output_rate == rate);
        const vspk_status s = rig.router->status();
        CHECK(s.offset_ppm == ppm);
        CHECK(s.offset_source == (ppm == 0 ? VSPK_OFFSET_NONE : VSPK_OFFSET_SAVED));
        const double nominal = ticks_per_second() / rate;
        EVENTUALLY(rig.driver->clock().valid &&
                   std::fabs((rig.driver->clock().ticks_per_frame / nominal - 1) * 1e6 + ppm) < 1);
    };
    rig.world->add("b", 48000, kTiming);
    CHECK(rig.router->start() == VSPK_OK);
    uses(48000, 120);
    rig.world->set_rate("a", 44100);
    uses(44100, -80);
    rig.world->set_rate("a", 96000);
    uses(96000, 0);
    rig.world->set_rate("a", 48000);
    uses(48000, 120);
    rig.world->remove("a");
    EVENTUALLY(rig.state() == VSPK_STATE_MISSING);
    rig.world->add("a", 44100, kTiming);
    uses(44100, -80);
    CHECK(rig.router->set_output("b") == VSPK_OK);
    uses(48000, 40);
}

// ---- Other changes of the output

void timing_changes() {
    Rig rig;
    Driver &driver = *rig.driver;
    start_with_sound(rig);
    const auto changes = [&](vspk::OutputTiming timing, std::uint32_t target) {
        Recovery recovery(rig);
        rig.world->set_timing("a", timing);
        recovery.cause_ended();
        EVENTUALLY(driver.config().latency_frames == target + timing.latency);
        recovery.plays("change of the timing");
        const vspk_status s = rig.router->status();
        CHECK(s.target_latency_frames == target && s.buffer_frames == timing.buffer_frames);
        CHECK(s.reported_latency_frames == target + timing.latency);
    };
    changes(kOtherTiming, kOtherTarget);
    changes(kTiming, kTarget);
    // Each of the three alone.
    changes({256, 73, 31}, 2 * 256 + 73 + kMargin);
    changes({256, 90, 31}, 2 * 256 + 90 + kMargin);
    changes({256, 90, 50}, 2 * 256 + 90 + kMargin);

    // One that does not fit into the ring passes.
    Recovery recovery(rig);
    rig.world->set_timing("a", {8192, 73, 0});
    EVENTUALLY(!rig.runs());
    sleep_seconds(1.5);
    rig.world->set_timing("a", kTiming);
    recovery.cause_ended();
    recovery.plays("an impossible timing");
}

// Forth, back, and forth again: a timing is followed however it was left.
void timing_returns() {
    Rig rig;
    World &world = *rig.world;
    start_with_sound(rig);
    const auto follows = [&](const char *what) {
        Recovery recovery(rig);
        world.set_timing("a", kOtherTiming);
        recovery.cause_ended();
        EVENTUALLY(rig.router->status().target_latency_frames == kOtherTarget);
        recovery.plays(what);
    };
    follows("a change of the timing");
    const long token = world.sleep();
    EVENTUALLY(world.may_sleep(token));
    Recovery woken(rig);
    world.set_timing("a", kTiming);
    world.wake();
    woken.cause_ended();
    woken.plays("wake with the first timing");
    CHECK(rig.router->status().target_latency_frames == kTarget);
    follows("the same change after a sleep");

    // Back before the new output reads it.
    Recovery first(rig);
    world.set_timing("a", kTiming);
    first.plays("the way back");
    Recovery back(rig);
    world.hang_at_open = true;
    world.set_timing("a", kOtherTiming);
    EVENTUALLY(world.hanging == 1);
    world.set_timing("a", kTiming);
    world.hung = false;
    back.cause_ended();
    back.plays("a change that was taken back");
    CHECK(rig.router->status().target_latency_frames == kTarget);
    const int opens = world.open_count();
    sleep_seconds(3.2);
    CHECK(rig.runs() && world.open_count() == opens);
    follows("the same change after a while");
}

// A device may tell about the new latency before the new rate (F-81). The event names the rate.
void timing_before_the_rate() {
    Rig rig;
    World &world = *rig.world;
    start_with_sound(rig);
    Recovery recovery(rig);
    world.hang_at_stop = true;
    world.set_timing("a", {512, 73, 41});
    EVENTUALLY(world.hanging == 1);  // closing it because of the timing
    world.set_rate("a", 44100);
    world.hung = false;
    recovery.cause_ended();
    recovery.plays("a change of timing and rate", 44100);
    EVENTUALLY(rig.log.count(VSPK_ROUTER_EVENT_RESTARTED) == 1);
    const std::lock_guard guard(rig.log.lock);
    for (const Event &event : rig.log.events)
        if (event.type == VSPK_ROUTER_EVENT_RESTARTED)
            CHECK(event.message == "the output's rate has changed");
}

// A device that shows another timing while it is open: built anew once for each, not for ever.
void timing_never_fits() {
    Rig rig;
    World &world = *rig.world;
    start_with_sound(rig);
    for (const std::uint32_t latency : {50u, 60u}) {
        const int opens = world.open_count();
        world.show_timing("a", {512, 73, latency});
        sleep_seconds(4);
        CHECK(world.open_count() == opens + 1);
        CHECK(rig.runs());
        rig.check_sound();
    }
}

void attempts_fail() {
    Rig rig;
    start_with_sound(rig);
    for (bool World::*const failure : {&World::open_fails, &World::start_fails}) {
        Recovery recovery(rig);
        locked(rig, [&](World &w) { w.*failure = true; });
        rig.world->restart();
        sleep_seconds(2.5);
        CHECK(!rig.runs() && rig.state() != VSPK_STATE_STOPPED);
        locked(rig, [&](World &w) { w.*failure = false; });
        recovery.cause_ended();
        recovery.plays("failed attempts");
    }
}

void output_stalls() {
    Rig rig;
    World &world = *rig.world;
    start_with_sound(rig);

    // Nothing that is built plays: again every 3 s.
    const int opens = world.open_count();
    Recovery stalled(rig);
    const std::uint64_t begun = now();
    world.silent_up_to = 1000000;
    sleep_seconds(10);
    const int built = world.open_count() - opens;
    CHECK(built == 2 || built == 3);
    std::uint64_t before = begun;
    for (int i = 1; i <= built; i++) {
        const std::uint64_t at = world.open_time(opens + i);
        const double gap = static_cast<double>(at - before) / ticks_per_second();
        CHECK(gap >= 2.9 && gap < 5);
        before = at;
    }
    CHECK(rig.state() != VSPK_STATE_STOPPED && !rig.router->status().playing);
    world.silent_up_to = 0;
    stalled.cause_ended();
    EVENTUALLY(rig.runs() && world.sounds(opens, 48000));
    stalled.plays("end of a stall");

}

// Not in a dark wake, in which the router's loop goes on.
void output_stalls_in_the_dark() {
    Rig rig;
    World &world = *rig.world;
    start_with_sound(rig);
    int opens = world.open_count();
    Recovery dark(rig);
    world.available = false;
    world.stall();
    Liveness liveness(rig);
    liveness.watch(5);
    liveness.check();
    CHECK(world.open_count() == opens);
    // Afterwards sooner than otherwise, but not before 1.5 s, also if the look that comes once a
    // second is near.
    const int events = rig.log.count(VSPK_ROUTER_EVENT_STATUS);
    EVENTUALLY(rig.log.count(VSPK_ROUTER_EVENT_STATUS) > events);
    sleep_seconds(0.8);
    const std::uint64_t light = now();
    world.available = true;
    dark.cause_ended();
    EVENTUALLY(world.open_count() > opens);
    CHECK(static_cast<double>(world.open_time(opens + 1) - light) / ticks_per_second() >= 1.4);
    dark.plays("a dark wake with a stall");

    // An output that plays on by itself after a dark wake is left alone.
    opens = world.open_count();
    world.available = false;
    world.stall();
    sleep_seconds(4);
    world.silent_up_to = 0;
    world.available = true;
    sleep_seconds(2.5);
    EVENTUALLY(rig.runs());
    rig.check_sound();
    CHECK(world.open_count() == opens);
}

// ---- The audio system does not answer

void audio_hangs() {
    Rig rig;
    World &world = *rig.world;
    start_with_sound(rig);

    // The output itself plays on: nothing has changed when the answer comes.
    const int opens = world.open_count();
    CHECK(errors(rig) == 0);
    {
        Liveness liveness(rig);
        const std::uint64_t begun = now();
        world.hung = true;
        liveness.watch(7.5);
        CHECK(world.hanging == 1);
        liveness.check();
        CHECK(error_after(rig, begun) >= 4.9 && error_after(rig, begun) < 7.5);
        CHECK(world.open_count() == opens);
        world.hung = false;
    }
    sleep_seconds(1.5);
    CHECK(rig.runs() && world.open_count() == opens);
    rig.check_sound();
    CHECK(errors(rig) == 1);  // one for each time

    // It has restarted meanwhile.
    Recovery recovery(rig);
    world.hung = true;
    world.restart();
    Liveness liveness(rig);
    liveness.watch(7.5);
    liveness.check();
    CHECK(world.open_count() == opens);
    CHECK(errors(rig) == 2);
    world.hung = false;
    recovery.cause_ended();
    recovery.plays("a restart without answers");
    CHECK(errors(rig) == 2);
}

void audio_hangs_at_a_rate_change() {
    Rig rig;
    World &world = *rig.world;
    start_with_sound(rig);
    std::uint32_t old_rate = 48000;
    for (std::atomic<bool> World::*const call : {&World::hang_at_open, &World::hang_at_stop}) {
        const std::uint32_t rate = old_rate == 48000 ? 44100 : 48000;
        Recovery recovery(rig);
        world.*call = true;
        world.set_rate("a", rate);
        EVENTUALLY(world.hung);
        const std::uint64_t begun = now();
        Liveness liveness(rig);
        liveness.watch(7);
        CHECK(world.hanging == 1);
        liveness.check();
        CHECK(error_after(rig, begun) >= 4.8 && error_after(rig, begun) < 7);
        CHECK(rig.driver->config().output_rate == old_rate);
        world.hung = false;
        recovery.cause_ended();
        recovery.plays("a change of the rate without answers", rate);
        old_rate = rate;
    }
}

void audio_hangs_at_the_stop() {
    Rig rig;
    World &world = *rig.world;
    start_with_sound(rig);

    // stop() and start() wait for the answer, status() does not.
    const auto waits = [&](const std::function<void()> &call) {
        std::atomic<bool> returned{false};
        std::thread caller([&] {
            call();
            returned = true;
        });
        EVENTUALLY(world.hanging == 1);
        Liveness liveness(rig);
        liveness.watch(1.5);
        CHECK(!returned);
        liveness.check_status();
        world.hung = false;
        const std::uint64_t answered = now();
        caller.join();
        CHECK(seconds_since(answered) < 5);
    };
    world.hang_at_stop = true;
    waits([&] { rig.router->stop(); });
    rig.check_stopped();
    CHECK(rig.driver->device().configured);

    Recovery recovery(rig);
    world.hung = true;
    waits([&] { CHECK(rig.router->start() == VSPK_OK); });
    recovery.cause_ended();
    recovery.plays("a start without answers");
}

// ---- Another output is chosen meanwhile

// A call from a thread of its own.
class Call {
public:
    explicit Call(std::function<vspk_result()> call)
        : thread_([this, call = std::move(call)] {
              result_ = call();
              returned_ = true;
          }) {}
    ~Call() { if (thread_.joinable()) thread_.join(); }
    bool returned() const { return returned_; }
    vspk_result result() {
        EVENTUALLY(returned_);
        return result_;
    }

private:
    std::atomic<bool> returned_{false};
    std::atomic<vspk_result> result_{VSPK_OK};
    std::thread thread_;
};

// The answer about the old output, which is missing, is not taken for one about the new one.
void switches_from_a_missing_output() {
    Rig rig;
    World &world = *rig.world;
    world.add("b", 44100, kTiming);
    start_with_sound(rig);
    world.remove("a");
    EVENTUALLY(rig.state() == VSPK_STATE_MISSING);
    Recovery recovery(rig);
    world.hung = true;
    EVENTUALLY(world.hanging == 1);
    Call call([&] { return rig.router->set_output("b"); });
    sleep_seconds(0.5);
    world.hung = false;
    recovery.cause_ended();
    CHECK(call.result() == VSPK_OK);
    recovery.plays("another choice than a missing output", 44100);
    CHECK(world.opened_uid() == "b" && world.outputs == 1);
}

void switches_in_the_dark() {
    Rig rig;
    World &world = *rig.world;
    world.add("b", 44100, kTiming);
    start_with_sound(rig);
    const int starts = world.start_count();
    Recovery recovery(rig);
    world.available = false;
    world.stall();
    sleep_seconds(1.2);
    const std::uint64_t begun = now();
    CHECK(rig.router->set_output("b") == VSPK_OK);
    CHECK(seconds_since(begun) < 3);
    sleep_seconds(1.5);
    CHECK(world.start_count() == starts && !rig.runs());
    world.available = true;
    recovery.cause_ended();
    recovery.plays("another choice without audio", 44100);
    CHECK(world.opened_uid() == "b" && world.outputs == 1);
}

// ---- Sleep

// An attempt that fails after the sleep has begun does not count, and a call that waits for it does
// not fail.
void opening_fails_in_the_sleep() {
    Rig rig;
    World &world = *rig.world;
    world.add("b", 48000, kTiming);
    const auto count = [&] {
        const std::lock_guard guard(rig.log.lock);
        int n = 0;
        for (const Event &e : rig.log.events)
            n += e.type == VSPK_ROUTER_EVENT_ERROR || e.status.state == VSPK_STATE_MISSING;
        return n;
    };
    // `begin` leads to an attempt that waits; it fails in the sleep. All is well before the wake.
    const auto fails = [&](const char *what, bool removed, const std::function<void()> &begin,
                           const std::function<void()> &end) {
        Recovery recovery(rig);
        world.hang_at_open = true;
        begin();
        EVENTUALLY(world.hanging == 1);
        const long token = world.sleep();
        sleep_seconds(0.2);
        if (removed) {
            world.remove("a");
            world.remove("b");
        } else {
            locked(rig, [](World &w) { w.open_fails = true; });
        }
        world.hung = false;
        EVENTUALLY(world.may_sleep(token));
        end();
        sleep_seconds(1.2);
        CHECK(rig.state() == VSPK_STATE_STOPPED && world.outputs == 0);
        CHECK(count() == 0);
        if (removed) {
            world.add("a", 48000, kTiming);
            world.add("b", 48000, kTiming);
        }
        locked(rig, [](World &w) { w.open_fails = false; });
        world.wake();
        recovery.cause_ended();
        recovery.plays(what);
        CHECK(count() == 0);
    };
    rig.driver->play(Signal::kNumbers);
    for (const bool removed : {false, true}) {
        std::unique_ptr<Call> call;
        const auto returns = [&] { CHECK(call->result() == VSPK_OK); };
        fails("start() in a sleep", removed,
              [&] { call = std::make_unique<Call>([&] { return rig.router->start(); }); }, returns);
        fails("a rebuild in a sleep", removed, [&] { world.restart(); }, [] {});
        fails("set_output() in a sleep", removed,
              [&] { call = std::make_unique<Call>([&] { return rig.router->set_output("b"); }); },
              returns);
        CHECK(world.opened_uid() == "b");
        CHECK(rig.router->set_output("a") == VSPK_OK);
        rig.router->stop();
    }
}

// The system need not wait for a router that has gone.
void destroyed_before_the_sleep() {
    Rig rig;
    World &world = *rig.world;
    start_with_sound(rig);
    world.hang_at_stop = true;
    const long token = world.sleep();
    EVENTUALLY(world.hanging == 1);
    CHECK(!world.may_sleep(token));
    std::thread caller([&] { rig.destroy(); });
    sleep_seconds(0.5);
    world.hung = false;
    caller.join();
    CHECK(world.may_sleep(token));
    EVENTUALLY(!rig.driver->has_router());
}

void sleeps() {
    Rig rig;
    Driver &driver = *rig.driver;
    World &world = *rig.world;
    start_with_sound(rig);
    const int opens = world.open_count();
    Recovery recovery(rig);

    const std::uint64_t asked = now();
    const long token = world.sleep();
    EVENTUALLY(world.may_sleep(token));
    const World::AllowedSleep allowed = world.allowed_sleep(token);
    CHECK(static_cast<double>(allowed.at - asked) / ticks_per_second() < 2);
    CHECK(allowed.outputs == 0 && allowed.threads == 0);
    EVENTUALLY(rig.state() == VSPK_STATE_STOPPED);
    EVENTUALLY(rig.log.saw_state(VSPK_STATE_STOPPED));

    // Nothing opens an output before the wake, neither changes nor another broker; the loop goes
    // on.
    Liveness liveness(rig);
    world.set_rate("a", 44100);
    liveness.watch(1.5);
    world.restart();
    world.set_timing("a", kOtherTiming);
    liveness.watch(1.5);
    liveness.check();
    CHECK(rig.router->status().attached && driver.config().output_rate == 48000);
    rig.broker.kill();
    EVENTUALLY(!rig.router->status().attached);
    CHECK(rig.state() == VSPK_STATE_STOPPED);
    rig.broker.start();
    EVENTUALLY(rig.router->status().attached && driver.attached());
    sleep_seconds(1.2);
    CHECK(rig.state() == VSPK_STATE_STOPPED);
    CHECK(world.open_count() == opens && world.outputs == 0);
    CHECK(driver.device().configured && driver.device().output_rate == 48000);

    world.wake();
    recovery.cause_ended();
    recovery.plays("wake", 44100);
    CHECK(rig.router->status().target_latency_frames == kOtherTarget);

    // The wake comes at once, and in the middle of a change.
    for (const double delay : {0.0, 0.5}) {
        locked(rig, [&](World &w) { w.start_delay = delay; });
        Recovery quick(rig);
        const int before = world.open_count();
        world.set_rate("a", delay == 0 ? 48000 : 44100);
        if (delay != 0) EVENTUALLY(world.open_count() > before);
        const long next = world.sleep();
        world.wake();
        quick.cause_ended();
        EVENTUALLY(world.may_sleep(next));
        quick.plays("wake at once", delay == 0 ? 48000 : 44100);
    }

    // Asleep while the output starts.
    locked(rig, [](World &w) { w.start_delay = 1; });
    Recovery starting(rig);
    const int before = world.open_count();
    world.set_rate("a", 48000);
    EVENTUALLY(world.open_count() > before);
    const long last = world.sleep();
    EVENTUALLY(world.may_sleep(last));
    CHECK(world.allowed_sleep(last).outputs == 0 && world.allowed_sleep(last).threads == 0);
    sleep_seconds(1.5);
    CHECK(rig.state() == VSPK_STATE_STOPPED && world.outputs == 0);
    world.wake();
    starting.cause_ended();
    starting.plays("wake after a sleep at a start");

    // It can be stopped in its sleep.
    const long stopped = world.sleep();
    EVENTUALLY(world.may_sleep(stopped));
    rig.router->stop();
    rig.check_stopped();
}

void wakes_in_the_dark() {
    Rig rig;
    World &world = *rig.world;
    start_with_sound(rig);
    const int opens = world.open_count();
    const int starts = world.start_count();
    Recovery recovery(rig);
    const long token = world.sleep();
    EVENTUALLY(world.may_sleep(token));
    world.available = false;
    world.wake();
    Liveness liveness(rig);
    liveness.watch(4);
    liveness.check();
    CHECK(world.start_count() == starts && world.open_count() == opens);
    CHECK(!rig.runs());
    world.available = true;
    recovery.cause_ended();
    recovery.plays("wake without audio");
}

void sleeps_without_answers() {
    Rig rig;
    World &world = *rig.world;
    start_with_sound(rig);
    const auto allowed_late = [&] {
        world.hang_at_stop = true;
        const std::uint64_t asked = now();
        const long token = world.sleep();
        Liveness liveness(rig);
        while (!world.may_sleep(token) && seconds_since(asked) < 15) liveness.look();
        liveness.check();
        CHECK(world.may_sleep(token));
        const double seconds =
            static_cast<double>(world.allowed_sleep(token).at - asked) / ticks_per_second();
        std::printf("     sleep allowed after %.2f s\n", seconds);
        CHECK(seconds >= 4.8 && seconds < 7);
    };

    // The answer comes during the sleep.
    int opens = world.open_count();
    Recovery during(rig);
    allowed_late();
    world.hung = false;
    EVENTUALLY(world.outputs == 0 && rig.state() == VSPK_STATE_STOPPED);
    sleep_seconds(1.5);
    CHECK(world.open_count() == opens && rig.state() == VSPK_STATE_STOPPED);
    world.wake();
    during.cause_ended();
    during.plays("wake after a sleep without answers");

    // It comes after the wake.
    opens = world.open_count();
    Recovery after(rig);
    allowed_late();
    world.wake();
    sleep_seconds(0.5);
    CHECK(world.open_count() == opens);
    world.hung = false;
    after.cause_ended();
    after.plays("an answer after the wake");
}

// start() succeeds without an output that plays, and nothing is published before it does.
void starts_in_the_dark() {
    Rig rig;
    World &world = *rig.world;
    Recovery recovery(rig);
    world.available = false;
    const std::uint64_t begun = now();
    CHECK(rig.router->start() == VSPK_OK);
    CHECK(seconds_since(begun) < 4);
    rig.driver->play(Signal::kNumbers);
    sleep_seconds(2);
    CHECK(world.start_count() == 0 && !rig.runs());
    CHECK(rig.router->status().attached && !rig.driver->config().configured);
    world.available = true;
    recovery.cause_ended();
    recovery.plays("a start without audio");
    CHECK(rig.driver->callbacks_at_config() > 0);
}

// ---- How changes are noticed

// So is a client's request. The router needs a process of its own, because the broker tells its
// clients apart by their processes.
void notices_a_request() {
    Broker broker;
    broker.start();
    Driver driver(broker.service);
    EVENTUALLY(driver.attached());
    Process router;
    router.start({own_path, "--router", broker.service});
    EVENTUALLY(driver.notified_config().configured);
    std::uint32_t rate = 48000;
    const std::uint64_t begun = now();
    for (int i = 1; i <= 4; i++) {
        while (seconds_since(begun) < 1.25 * i) usleep(1000);
        rate = rate == 48000 ? 44100 : 48000;
        const std::uint64_t asked = now();
        driver.request_rate(rate);
        EVENTUALLY(driver.config().output_rate == rate);
        CHECK(seconds_since(asked) < 0.45);
    }
}

void do_change(Rig &rig, int which) {
    World &world = *rig.world;
    switch (which) {
        case 0: world.set_rate("a", 44100); break;
        case 1: world.set_timing("a", kOtherTiming); break;
        case 2: world.restart(false); break;
        case 3: world.restart(true); break;
        default: world.set_rate("a", 48000);
    }
}

// By the notification: at every phase of the look that comes once a second, sooner than half of it.
void notices_by_listening() {
    Rig rig;
    start_with_sound(rig);
    int which = 0;
    for (const double phase : {0.05, 0.3, 0.55, 0.8}) {
        const int events = rig.log.count(VSPK_ROUTER_EVENT_STATUS);
        EVENTUALLY(rig.log.count(VSPK_ROUTER_EVENT_STATUS) > events);
        sleep_seconds(phase);
        const int opens = rig.world->open_count();
        const std::uint64_t changed = now();
        do_change(rig, which++);
        EVENTUALLY(rig.world->open_count() > opens);
        CHECK(static_cast<double>(rig.world->open_time(opens + 1) - changed) /
                  ticks_per_second() < 0.45);
        EVENTUALLY(rig.runs());
        rig.check_sound();
    }
}

// The look that comes once a second may follow the first callback at once. With a long buffer there
// is no second one yet, which does not mean that the output has stopped.
void running_stays_running() {
    Rig rig;
    rig.world->set_timing("a", {4096, 73, 0});
    start_with_sound(rig);
    std::uint32_t rate = 48000;
    for (int i = 0; i < 10; i++) {
        const int events = rig.log.count(VSPK_ROUTER_EVENT_STATUS);
        EVENTUALLY(rig.log.count(VSPK_ROUTER_EVENT_STATUS) > events);
        sleep_seconds(0.45 + 0.055 * i);
        const int restarts = rig.log.count(VSPK_ROUTER_EVENT_RESTARTED);
        rate = rate == 48000 ? 44100 : 48000;
        rig.world->set_rate("a", rate);
        EVENTUALLY(rig.log.count(VSPK_ROUTER_EVENT_RESTARTED) > restarts);
        const std::uint64_t restarted = now();
        sleep_seconds(0.4);
        const std::lock_guard guard(rig.log.lock);
        for (const Event &event : rig.log.events)
            CHECK(event.at < restarted || event.type != VSPK_ROUTER_EVENT_STATE);
    }
}

void notices_by_looking() {
    Rig rig;
    World &world = *rig.world;
    start_with_sound(rig);
    world.listeners = false;
    std::uint32_t rate = 48000;
    for (int which = 0; which < 5; which++) {
        if (which == 0) rate = 44100;
        if (which == 4) rate = 48000;
        const int opens = world.open_count();
        Recovery recovery(rig);
        const std::uint64_t changed = now();
        do_change(rig, which);
        recovery.cause_ended();
        EVENTUALLY(world.open_count() > opens);
        CHECK(static_cast<double>(world.open_time(opens + 1) - changed) / ticks_per_second() < 2);
        recovery.plays("a change without a notification", rate);
    }
    Recovery recovery(rig);
    world.remove("a");
    const std::uint64_t removed = now();
    EVENTUALLY(rig.state() == VSPK_STATE_MISSING);
    CHECK(seconds_since(removed) < 2);
    world.add("a", 44100, kTiming);
    recovery.cause_ended();
    recovery.plays("return without a notification", 44100);
}

const std::vector<List> kLists = {
    {"changes", {{"rate", rate_changes}, {"rate_published", rate_is_published_late}}},
    {"changes", {{"rate_request", client_asks_for_a_rate}, {"offsets", loads_offsets}}},
    {"changes", {{"request_again", client_changes_its_mind},
                 {"request_rebuild", client_asks_during_a_rebuild},
                 {"request_noticed", notices_a_request}}},
    {"changes", {{"timing", timing_changes}, {"timing_and_rate", timing_before_the_rate},
                 {"running", running_stays_running},
                 {"attempts_fail", attempts_fail}}},
    {"changes", {{"timing_returns", timing_returns}, {"timing_never_fits", timing_never_fits}}},
    {"changes", {{"listening", notices_by_listening}, {"looking", notices_by_looking}}},
    {"losses", {{"router_stops", router_stops}, {"router_crashes", router_crashes},
                {"audio_restarts", audio_restarts}}},
    {"losses", {{"broker", broker_dies}, {"broker_no_output", broker_dies_without_output}}},
    {"losses", {{"other_protocol", other_protocol}, {"output_returns", output_returns}}},
    {"losses", {{"replug_in_sleep", output_changes_during_sleep},
                {"start_in_the_dark", starts_in_the_dark}}},
    {"losses", {{"switch_missing", switches_from_a_missing_output},
                {"switch_in_the_dark", switches_in_the_dark}}},
    {"waits", {{"stall", output_stalls}, {"stall_in_the_dark", output_stalls_in_the_dark}}},
    {"waits", {{"hang", audio_hangs}, {"hang_stop", audio_hangs_at_the_stop}}},
    {"waits", {{"hang_rate", audio_hangs_at_a_rate_change}, {"dark_wake", wakes_in_the_dark}}},
    {"waits", {{"sleep", sleeps}, {"sleep_open_fails", opening_fails_in_the_sleep},
               {"destroy_in_sleep", destroyed_before_the_sleep}}},
    {"waits", {{"sleep_hang", sleeps_without_answers}}},
};

// Plays on an output of its own until the end of the input.
int run_router(const char *service) {
    const auto world = std::make_shared<World>();
    world->add("a", 48000, kTiming);
    vspk::Router::Options options;
    options.output_uid = "a";
    options.margin_frames = kMargin;
    options.service = service;
    vspk::Router router(std::move(options), std::make_unique<FakeAudio>(world),
                        std::make_unique<FakePower>(world), nullptr);
    CHECK(router.start() == VSPK_OK);
    char byte;
    while (read(STDIN_FILENO, &byte, 1) > 0) continue;
    return 0;
}

}  // namespace

int main(int argc, char **argv) {
    if (argc == 3 && std::strcmp(argv[1], "--router") == 0) return run_router(argv[2]);
    own_path = argv[0];
    return run_scenarios(argc, argv, kLists);
}
