// SPDX-License-Identifier: BSL-1.0
//
// The whole Router against a real broker, with outputs and a driver that this process plays.
//
//   router_test TEST_BROKER [SCENARIO]
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "rig.h"

namespace {

using namespace fake;
using Signal = Driver::Signal;

// ---- Scenarios

void plays() {
    Rig rig;
    Driver &driver = *rig.driver;
    CHECK(rig.router->status().state == VSPK_STATE_STOPPED);
    CHECK(rig.router->status().callbacks == 0);

    // Nothing is published before the output calls back.
    rig.world->start_delay = 0.5;
    const std::uint64_t begun = now();
    std::atomic<bool> started{false};
    std::thread watcher([&] {
        while (!started) {
            if (rig.world->output_callbacks == 0) {
                const bool configured = driver.config().configured;
                CHECK(!configured || rig.world->output_callbacks > 0);
            }
            usleep(5000);
        }
    });
    CHECK(rig.router->start() == VSPK_OK);
    started = true;
    watcher.join();
    CHECK(seconds_since(begun) >= 0.45);
    CHECK(rig.world->sleep_allowed > 0);

    vspk_status s = rig.router->status();
    CHECK(s.state == VSPK_STATE_RUNNING && s.attached && s.mode == VSPK_MODE_ALWAYS);
    CHECK(s.sample_rate == 48000 && s.buffer_frames == 512);
    CHECK(s.target_latency_frames == kTarget);
    CHECK(s.reported_latency_frames == kTarget + kTiming.latency);
    CHECK(!s.playing && std::isnan(s.latency_frames));
    CHECK(s.start_number == 0 && s.placements == 0 && s.output_restarts == 0);
    CHECK(s.offset_source == VSPK_OFFSET_NONE);

    // The driver was told, not just able to see it.
    EVENTUALLY(driver.notified_config().configured);
    const vspk_config c = driver.notified_config();
    CHECK(driver.callbacks_at_config() > 0);
    CHECK(c.output_rate == 48000 && c.latency_frames == kTarget + kTiming.latency);
    CHECK(c.rate_count == 3 && c.rates[0] == 44100 && c.rates[1] == 48000 && c.rates[2] == 96000);
    EVENTUALLY(driver.status().state == VSPK_OUTPUT_RUNNING);
    CHECK(driver.status().mode == VSPK_MODE_ALWAYS && driver.status().target == kTarget);

    // A sound comes out completely, at the target.
    driver.clear_clock();
    const std::size_t from = rig.world->block_count();
    driver.play(Signal::kNumbers);
    EVENTUALLY(rig.router->status().playing);
    EVENTUALLY(!std::isnan(rig.router->status().latency_frames));
    sleep_seconds(1.5);
    const fake::Heard heard = fake::listen(*rig.world, driver, from);
    CHECK(heard.frames > 24000 && heard.jumps == 0);
    CHECK(heard.first == Driver::kFirstWritten);
    CHECK(std::fabs(heard.min_latency - kTarget) <= 2);
    CHECK(std::fabs(heard.max_latency - kTarget) <= 2);
    s = rig.router->status();
    CHECK(std::fabs(s.latency_frames - kTarget) <= 2);
    CHECK(s.late_frames == 0 && s.lost_frames == 0 && s.missed_frames == 0);
    CHECK(s.skipped_frames == 0 && s.spare_frames >= 0 && s.clipped_samples == 0);
    CHECK(s.start_number == driver.start_number() && s.placements == 1);
    CHECK(s.seconds > 1 && s.callbacks > 0);
    EVENTUALLY(rig.log.count(VSPK_ROUTER_EVENT_SOUND_STARTED) == 1);
    CHECK(rig.log.count(VSPK_ROUTER_EVENT_STATUS) >= 1);
    CHECK(rig.log.saw_state(VSPK_STATE_RUNNING));
    CHECK(rig.log.count(VSPK_ROUTER_EVENT_ERROR) == 0);
    EVENTUALLY(driver.clock().refreshes >= 3);
    CHECK(driver.clock().valid && driver.clock().max_age < 2.5);
    CHECK(std::fabs(driver.clock().ticks_per_frame / (fake::ticks_per_second() / 48000) - 1) <
          100e-6);

    // Downmix, volume and mute.
    driver.play(Signal::kConstant);
    EVENTUALLY(plays_constant(rig, 0.5f));
    driver.set_volume(0.25f, false);
    EVENTUALLY(plays_constant(rig, 0.125f));
    driver.set_volume(0.25f, true);
    EVENTUALLY(rig.world->last_frame() == std::make_pair(0.0f, 0.0f));
    driver.set_volume(1, false);
    EVENTUALLY(plays_constant(rig, 0.5f));
    EVENTUALLY(rig.log.count(VSPK_ROUTER_EVENT_SOUND_STARTED) == 2);

    // Everything that was played has been handed over when stop() returns, exactly.
    s = rig.router->status();
    rig.router->stop();
    CHECK(rig.router->status().recording_lost_frames == 0);
    {
        const std::vector<float> played = rig.world->all_samples();
        const std::lock_guard guard(rig.log.lock);
        CHECK(rig.log.last_rate == 48000);
        CHECK(rig.log.audio.size() == played.size());
        CHECK(std::memcmp(rig.log.audio.data(), played.data(), played.size() * sizeof(float)) == 0);
    }
    rig.check_stopped();
    CHECK(rig.router->status().callbacks >= s.callbacks);
    rig.router->stop();  // once more does nothing

    // The virtual device stays, and another router is welcome.
    CHECK(driver.config().configured && driver.config().output_rate == 48000);
    vspk_attachment other;
    CHECK(vspk::attach_to_broker(rig.broker.service, VSPK_ROLE_ROUTER, &other) == 0);
    vspk_client_detach(&other);
    EVENTUALLY(!driver.has_router());

    // Starting again joins the running sound.
    driver.play(Signal::kNumbers);
    sleep_seconds(0.5);
    rig.world->start_delay = 0;
    CHECK(rig.router->start() == VSPK_OK);
    CHECK(rig.runs());
    rig.check_sound();
    CHECK(rig.router->status().late_frames == 0 && rig.router->status().lost_frames == 0);
    CHECK(rig.router->status().callbacks > s.callbacks);
    CHECK(rig.router->status().seconds < s.seconds);

    // Destroyed while it runs.
    rig.destroy();
    EVENTUALLY(!driver.has_router());
    sleep_seconds(1.2);  // a late callback would fail in enter()
}

void fails_to_start() {
    Rig rig;
    Driver &driver = *rig.driver;
    World &world = *rig.world;
    const auto starts = [&] {
        CHECK(rig.router->start() == VSPK_OK);
        CHECK(rig.runs());
        rig.router->stop();
        rig.check_stopped();
    };
    // Every failure leaves the router stopped and nothing published.
    const auto fails = [&](vspk_result expected) {
        const vspk_result result = rig.router->start();
        if (result != expected) std::fprintf(stderr, "result: %s\n", vspk_result_string(result));
        CHECK(result == expected);
        rig.check_stopped();
        CHECK(!driver.config().configured);
    };

    world.remove("a");
    fails(VSPK_ERROR_DEVICE_NOT_FOUND);
    world.add("a", 48000, kTiming);
    world.refused.insert("a");
    fails(VSPK_ERROR_DEVICE_REFUSED);
    world.refused.clear();
    world.add("a", 48000, {8192, 73, 0});  // the target exceeds half the ring
    fails(VSPK_ERROR_DEVICE_REFUSED);
    world.add("a", 48000, kTiming);
    world.open_fails = true;
    fails(VSPK_ERROR_OUTPUT);
    world.open_fails = false;
    world.start_fails = true;
    fails(VSPK_ERROR_OUTPUT);
    world.start_fails = false;
    rig.broker.admit("com.example.other");
    fails(VSPK_ERROR_REFUSED);
    rig.broker.admit(Broker::kIdentifier);

    vspk_attachment other;
    CHECK(vspk::attach_to_broker(rig.broker.service, VSPK_ROLE_ROUTER, &other) == 0);
    CHECK(rig.router->start() == VSPK_ERROR_BUSY);
    CHECK(rig.router->status().state == VSPK_STATE_STOPPED && world.outputs == 0);
    vspk_client_detach(&other);
    EVENTUALLY(!driver.has_router());

    // After each of them it can start.
    starts();
    world.remove("a");
    CHECK(rig.router->start() == VSPK_ERROR_DEVICE_NOT_FOUND);
    world.add("a", 48000, kTiming);
    starts();
    world.start_fails = true;
    CHECK(rig.router->start() == VSPK_ERROR_OUTPUT);
    world.start_fails = false;
    starts();
    rig.broker.kill();
    CHECK(rig.router->start() == VSPK_ERROR_NO_BROKER);
    CHECK(rig.state() == VSPK_STATE_STOPPED && world.outputs == 0);
    rig.broker.start();
    EVENTUALLY(driver.attached());
    starts();

    // Twice: the running router does not notice.
    CHECK(rig.router->start() == VSPK_OK);
    CHECK(rig.router->start() == VSPK_ERROR_STATE);
    CHECK(rig.runs());
    CHECK(rig.router->status().output_restarts == 0);
    rig.router->stop();
    rig.check_stopped();
}

// start() waits up to 2 s for the first callback and then succeeds without it. Nothing is published
// before the output plays.
void starts_a_silent_output() {
    Rig rig;
    rig.world->silent_up_to = 1000000;
    const std::uint64_t begun = now();
    const vspk_result result = rig.router->start();
    CHECK(seconds_since(begun) >= 1.8 && seconds_since(begun) < 10);
    CHECK(result == VSPK_OK);
    CHECK(rig.state() == VSPK_STATE_STARTING);
    sleep_seconds(1.5);
    CHECK(!rig.driver->config().configured);
    rig.world->silent_up_to = 0;
    EVENTUALLY(rig.runs());
    EVENTUALLY(rig.driver->notified_config().configured);
    CHECK(rig.driver->callbacks_at_config() > 0);
    rig.driver->play(Signal::kNumbers);
    rig.check_sound();
}

void rebuilds_a_stalled_output() {
    Rig rig;
    CHECK(rig.router->start() == VSPK_OK);
    rig.driver->play(Signal::kNumbers);
    rig.check_sound();
    const int opens = rig.world->open_count();

    rig.world->stall();
    std::uint64_t begun = now();
    while (rig.world->open_count() == opens && seconds_since(begun) < 20) usleep(5000);
    CHECK(rig.world->open_count() == opens + 1);
    CHECK(seconds_since(begun) >= 2.9 && seconds_since(begun) < 15);
    EVENTUALLY(rig.runs());
    CHECK(rig.router->status().output_restarts == 1);
    EVENTUALLY(rig.log.count(VSPK_ROUTER_EVENT_RESTARTED) == 1);
    rig.check_sound();

    // Not while no output can run, however long.
    rig.world->available = false;
    rig.world->stall();
    sleep_seconds(5.5);
    CHECK(rig.world->open_count() == opens + 1);
    CHECK(rig.router->status().output_restarts == 1);
    rig.world->available = true;
    EVENTUALLY(rig.router->status().output_restarts == 2);
    EVENTUALLY(rig.runs());
    rig.check_sound();
}

// Some callbacks still come, so the output has not stopped (F-43).
void rebuilds_an_output_that_nearly_stops() {
    Rig rig;
    CHECK(rig.router->start() == VSPK_OK);
    rig.driver->play(Signal::kNumbers);
    rig.check_sound();
    const int opens = rig.world->open_count();

    // Two of three are enough to go on, although frames are missed.
    rig.world->slow_down(2, 3);
    sleep_seconds(5);
    CHECK(rig.world->open_count() == opens);

    const std::uint64_t begun = now();
    rig.world->slow_down(1, 40);
    while (rig.world->open_count() == opens && seconds_since(begun) < 20) usleep(5000);
    CHECK(rig.world->open_count() == opens + 1);
    CHECK(seconds_since(begun) < 5);
    EVENTUALLY(rig.runs());
    CHECK(rig.router->status().output_restarts == 1);
    EVENTUALLY(rig.log.count(VSPK_ROUTER_EVENT_RESTARTED) == 1);
    rig.check_sound();
    sleep_seconds(4);
    CHECK(rig.world->open_count() == opens + 1);
}

void waits_for_a_missing_output() {
    Rig rig;
    Driver &driver = *rig.driver;
    CHECK(rig.router->start() == VSPK_OK);
    driver.play(Signal::kNumbers);
    rig.check_sound();

    // Another device is there, but it is not the chosen one.
    rig.world->add("b", 48000, kOtherTiming);
    rig.world->remove("a");
    EVENTUALLY(rig.state() == VSPK_STATE_MISSING);
    driver.clear_clock();
    EVENTUALLY(rig.log.saw_state(VSPK_STATE_MISSING));
    EVENTUALLY(driver.status().state == VSPK_OUTPUT_MISSING);
    sleep_seconds(2.5);
    CHECK(rig.state() == VSPK_STATE_MISSING && rig.router->status().attached);
    CHECK(!rig.router->status().playing);
    CHECK(rig.world->opened_uid() == "a");
    CHECK(driver.config().configured && driver.config().output_rate == 48000);
    EVENTUALLY(driver.clock().refreshes >= 2);
    CHECK(driver.clock().valid && driver.clock().max_age < 2.5);

    // It returns with another ID, rate and timing.
    rig.world->add("a", 44100, kOtherTiming);
    EVENTUALLY(rig.runs());
    EVENTUALLY(driver.notified_config().output_rate == 44100);
    CHECK(driver.callbacks_at_config() > 0);
    CHECK(driver.config().latency_frames == kOtherTarget + kOtherTiming.latency);
    CHECK(rig.router->status().sample_rate == 44100);
    CHECK(rig.router->status().target_latency_frames == kOtherTarget);
    CHECK(rig.router->status().output_restarts >= 1);
    rig.check_sound();
    EVENTUALLY(rig.log.last_rate == 44100);

    // The rate alone changes.
    const std::uint64_t restarts = rig.router->status().output_restarts;
    rig.world->set_rate("a", 48000);
    EVENTUALLY(driver.notified_config().output_rate == 48000);
    CHECK(driver.callbacks_at_config() > 0);
    CHECK(rig.router->status().sample_rate == 48000);
    CHECK(rig.router->status().output_restarts == restarts + 1);
    EVENTUALLY(rig.runs());
    rig.check_sound();
}

void survives_the_broker() {
    Rig rig;
    CHECK(rig.router->start() == VSPK_OK);
    rig.driver->play(Signal::kNumbers);
    rig.check_sound();
    for (int i = 0; i < 2; i++) {
        rig.broker.kill();
        EVENTUALLY(!rig.router->status().attached);
        CHECK(rig.state() != VSPK_STATE_STOPPED);
        EVENTUALLY(!rig.driver->attached());
        if (i == 1) sleep_seconds(1.5);
        rig.broker.start();
        EVENTUALLY(rig.runs());
        EVENTUALLY(rig.driver->attached() && rig.driver->has_router());
        EVENTUALLY(rig.driver->config().configured);
        CHECK(rig.driver->config().output_rate == 48000);
        rig.check_sound();
        EVENTUALLY(rig.driver->clock().valid);
    }
    CHECK(rig.log.count(VSPK_ROUTER_EVENT_STATE) >= 2);

    // It can also be stopped while there is none.
    rig.broker.kill();
    EVENTUALLY(!rig.router->status().attached);
    rig.router->stop();
    CHECK(rig.state() == VSPK_STATE_STOPPED && rig.world->outputs == 0);
}

void changes_the_output() {
    Rig rig;
    Driver &driver = *rig.driver;
    World &world = *rig.world;
    world.add("b", 44100, kOtherTiming);
    world.add("refused", 48000, kTiming);
    world.refused.insert("refused");
    world.add("huge", 48000, {8192, 73, 0});
    CHECK(rig.router->start() == VSPK_OK);
    driver.play(Signal::kNumbers);
    rig.check_sound();

    CHECK(rig.router->set_output("b") == VSPK_OK);
    CHECK(world.opened_uid() == "b" && world.outputs == 1);
    EVENTUALLY(rig.runs());
    CHECK(rig.router->status().sample_rate == 44100);
    CHECK(rig.router->status().target_latency_frames == kOtherTarget);
    CHECK(rig.router->status().output_restarts >= 1);
    EVENTUALLY(driver.notified_config().output_rate == 44100);
    CHECK(driver.config().latency_frames == kOtherTarget + kOtherTiming.latency);
    rig.check_sound();

    // One that does not work leaves the old one playing.
    const auto keeps_playing = [&](const char *uid, vspk_result expected) {
        CHECK(rig.router->set_output(uid) == expected);
        EVENTUALLY(rig.runs());
        CHECK(world.opened_uid() == "b" && world.outputs == 1);
        CHECK(rig.router->status().sample_rate == 44100);
        rig.check_sound();
        CHECK(driver.config().output_rate == 44100);
    };
    keeps_playing("nothing", VSPK_ERROR_DEVICE_NOT_FOUND);
    keeps_playing("refused", VSPK_ERROR_DEVICE_REFUSED);
    keeps_playing("huge", VSPK_ERROR_DEVICE_REFUSED);

    // The choice holds for the next start.
    rig.router->stop();
    rig.check_stopped();
    CHECK(rig.router->start() == VSPK_OK);
    CHECK(world.opened_uid() == "b");
    rig.router->stop();
    CHECK(rig.router->set_output("a") == VSPK_OK);
    CHECK(rig.state() == VSPK_STATE_STOPPED && world.outputs == 0);
    CHECK(rig.router->start() == VSPK_OK);
    CHECK(world.opened_uid() == "a");
    rig.check_sound();
}

// Plays 0.25 on both channels, whatever comes in.
class FixedProcessor final : public vspk::Processor {
public:
    struct Shared {
        std::atomic<int> prepared{0};
        std::atomic<int> processed{0};
        std::atomic<bool> unprepared{false};
        std::atomic<bool> destroyed{false};
        std::atomic<double> rate{0};
        std::atomic<std::uint32_t> max_frames{0};
    };
    explicit FixedProcessor(Shared *shared) : shared_(shared) {}
    ~FixedProcessor() override { shared_->destroyed = true; }
    void prepare(double rate, std::uint32_t max_frames) override {
        shared_->rate = rate;
        shared_->max_frames = max_frames;
        shared_->prepared++;
    }
    std::uint32_t latency_frames() const override { return 77; }
    void process(const float *, float *out, std::uint32_t frames) VSPK_REALTIME override {
        if (shared_->prepared == 0 || frames > shared_->max_frames) shared_->unprepared = true;
        shared_->processed++;
        for (std::size_t i = 0; i < std::size_t{frames} * 2; i++) out[i] = 0.25f;
    }

private:
    Shared *const shared_;
};

void takes_another_processor() {
    FixedProcessor::Shared first, second;
    Rig rig;
    CHECK(rig.router->set_processor(std::make_unique<FixedProcessor>(&first)) == VSPK_OK);
    CHECK(rig.router->start() == VSPK_OK);
    CHECK(rig.router->status().target_latency_frames == kTarget);
    CHECK(rig.router->status().reported_latency_frames == kTarget + 77 + kTiming.latency);
    EVENTUALLY(rig.driver->config().latency_frames == kTarget + 77 + kTiming.latency);
    // It is called for silence too.
    EVENTUALLY(first.processed > 0 && rig.world->last_frame() == std::make_pair(0.25f, 0.25f));
    CHECK(first.prepared == 1 && first.rate == 48000 && !first.unprepared);

    CHECK(rig.router->set_processor(std::make_unique<FixedProcessor>(&second)) == VSPK_ERROR_STATE);
    CHECK(rig.router->set_processor(nullptr) == VSPK_ERROR_STATE);
    CHECK(second.prepared == 0 && !first.destroyed && rig.runs());

    // Every new output prepares it again.
    rig.world->set_rate("a", 44100);
    EVENTUALLY(first.prepared == 2 && first.rate == 44100);
    EVENTUALLY(rig.runs());

    rig.router->stop();
    CHECK(rig.router->set_processor(nullptr) == VSPK_OK);
    EVENTUALLY(first.destroyed);
    CHECK(!first.unprepared);
    rig.world->set_rate("a", 48000);
    CHECK(rig.router->start() == VSPK_OK);
    CHECK(rig.router->status().reported_latency_frames == kTarget + kTiming.latency);
    rig.driver->play(Signal::kConstant);
    EVENTUALLY(plays_constant(rig, 0.5f));
}

void callbacks_may_call() {
    Rig rig;
    rig.world->add("b", 48000, kOtherTiming);
    vspk::Router *const router = rig.router.get();  // valid while the destructor runs, too
    std::atomic<int> step{0};
    std::atomic<int> heard{0};
    rig.log.on_audio = [&] {
        (void)router->status();
        heard++;
    };
    rig.log.on_event = [&](const Event &event) {
        (void)router->status();
        if (event.type != VSPK_ROUTER_EVENT_STATUS) return;
        if (step == 0) {
            CHECK(router->set_output("b") == VSPK_OK);
            CHECK(router->set_output("nothing") == VSPK_ERROR_DEVICE_NOT_FOUND);
            step = 1;
        } else if (step == 1) {
            router->stop();
            CHECK(router->status().state == VSPK_STATE_STOPPED);
            CHECK(router->set_processor(nullptr) == VSPK_OK);
            CHECK(router->start() == VSPK_OK);
            step = 2;
        } else if (step == 2) {
            router->stop();
            step = 3;
        }
    };
    CHECK(rig.router->start() == VSPK_OK);
    EVENTUALLY(step == 3);
    CHECK(rig.world->opened_uid() == "b" && heard > 0);
    rig.check_stopped();
    CHECK(rig.router->start() == VSPK_OK);
    CHECK(rig.runs());
    rig.destroy();
    sleep_seconds(0.3);
}

// Audio waits for a slow callback for 4 s; what comes after that is dropped and counted.
void counts_what_a_slow_callback_loses() {
    Rig rig;
    std::atomic<bool> block{true};
    std::atomic<bool> blocked{false};
    rig.log.on_audio = [&] {
        blocked = blocked || block;
        while (block) usleep(5000);
    };
    CHECK(rig.router->start() == VSPK_OK);
    EVENTUALLY(blocked);
    const std::size_t from = rig.world->all_samples().size() / 2;
    const std::uint64_t begun = now();
    while (rig.router->status().recording_lost_frames == 0 && seconds_since(begun) < 20)
        usleep(5000);
    CHECK(rig.router->status().recording_lost_frames > 0);
    const std::size_t waited = rig.world->all_samples().size() / 2 - from;
    CHECK(waited > 34 * 4800 && waited < 60 * 4800);
    CHECK(rig.runs());
    sleep_seconds(0.5);
    block = false;
    EVENTUALLY(rig.log.frames() > 3 * 48000);
    rig.router->stop();
    const std::uint64_t lost = rig.router->status().recording_lost_frames;
    CHECK(lost > 3 * 4800);
    CHECK(rig.log.frames() + lost == rig.world->all_samples().size() / 2);

    // The counter does not begin again.
    CHECK(rig.router->start() == VSPK_OK);
    CHECK(rig.router->status().recording_lost_frames >= lost);
}

const std::vector<List> kLists = {
    {"", {{"plays", plays}, {"callbacks", callbacks_may_call}}},
    {"", {{"stall", rebuilds_a_stalled_output},
          {"slow", rebuilds_an_output_that_nearly_stops}, {"processor", takes_another_processor}}},
    {"",
     {{"missing", waits_for_a_missing_output}, {"overflow", counts_what_a_slow_callback_loses}}},
    {"",
     {{"broker", survives_the_broker},
      {"set_output", changes_the_output},
      {"start", fails_to_start}}},
    // Only by name: a CTest entry of its own.
    {"", {{"silent", starts_a_silent_output}}, true},
};

}  // namespace

int main(int argc, char **argv) { return run_scenarios(argc, argv, kLists); }
