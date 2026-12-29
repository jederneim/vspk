// SPDX-License-Identifier: BSL-1.0
//
// Another processor while the router runs, the levels (docs/SPEC.md 5.5), and a start that waits for the
// output or for another router (5.7): the whole Router in the world of fakes.h.
//
//   change_test TEST_BROKER [SCENARIO]
#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "downmix.h"
#include "rig.h"

namespace {

using namespace fake;
using Signal = Driver::Signal;

// The downmix with another gain, and what the tests want to know.
class TestProcessor final : public vspk::Processor {
public:
    struct Seen {
        std::atomic<int> prepared{0};
        std::atomic<int> processed{0};
        std::atomic<double> rate{0};
        std::atomic<bool> destroyed{false};
        std::atomic<bool> wrong{false};  // not prepared, or prepared while it was used
        std::atomic<bool> hold{false};   // prepare() waits
    };
    TestProcessor(Seen *seen, float gain, std::uint32_t latency = 0, double takes = 0)
        : seen_(seen), downmix_(gain), latency_(latency), takes_(takes) {}
    ~TestProcessor() override { seen_->destroyed = true; }
    void prepare(double rate, std::uint32_t) override {
        preparing_ = true;
        sleep_seconds(takes_);
        while (seen_->hold) usleep(1000);
        preparing_ = false;
        seen_->rate = rate;
        seen_->prepared++;
    }
    std::uint32_t latency_frames() const override { return latency_; }
    void process(const float *in, float *out, std::uint32_t frames) VSPK_REALTIME override {
        if (preparing_ || seen_->prepared == 0) seen_->wrong = true;
        seen_->processed++;
        downmix_.process(in, out, frames);
    }

private:
    Seen *const seen_;
    vspk::Downmix downmix_;
    const std::uint32_t latency_;
    const double takes_;
    std::atomic<bool> preparing_{false};
};
using Seen = TestProcessor::Seen;

std::unique_ptr<TestProcessor> make(Seen &seen, float gain, std::uint32_t latency = 0,
                                    double takes = 0) {
    return std::make_unique<TestProcessor>(&seen, gain, latency, takes);
}

constexpr float left_of(float gain) {
    return gain * (constant(0) + 0.70710678f * (constant(2) + constant(4) + constant(6)));
}

void play_constant(Rig &rig, float gain) {
    rig.driver->play(Signal::kConstant);
    EVENTUALLY(plays_constant(rig, gain));
}

// The left channel from sample `from` on goes from one value to the other in 20 ms, without a step.
void check_fade(Rig &rig, std::size_t from, float a, float b) {
    const std::vector<float> all = rig.world->all_samples();
    const float step = std::fabs(b - a) / (0.020f * 48000);
    std::size_t moving = 0;
    float before = a;
    for (std::size_t i = from; i < all.size(); i += 2) {
        CHECK(std::fabs(all[i] - before) <= 1.1f * step);
        if (all[i] != before) moving++;
        before = all[i];
    }
    CHECK(near(before, b));
    CHECK(moving > 950 && moving < 970);
}

// "The render callback fades from the old one to the new one within about 20 ms."
void fades_during_a_sound() {
    Rig rig;
    CHECK(rig.router->start() == VSPK_OK);
    play_constant(rig, 0.5f);
    const vspk_status before = rig.router->status();
    const int opens = rig.world->open_count();

    Seen first, second;
    std::size_t from = rig.world->all_samples().size();
    rig.router->set_processor(make(first, 0.25f));
    EVENTUALLY(plays_constant(rig, 0.25f));
    check_fade(rig, from, left_of(0.5f), left_of(0.25f));

    from = rig.world->all_samples().size();
    rig.router->set_processor(make(second, 0.6f));
    CHECK(first.destroyed && !first.wrong);
    EVENTUALLY(plays_constant(rig, 0.6f));
    check_fade(rig, from, left_of(0.25f), left_of(0.6f));

    from = rig.world->all_samples().size();
    rig.router->set_processor(nullptr);
    CHECK(second.destroyed && !second.wrong);
    EVENTUALLY(plays_constant(rig, 0.5f));
    check_fade(rig, from, left_of(0.6f), left_of(0.5f));

    sleep_seconds(1.1);
    const vspk_status s = rig.router->status();
    CHECK(rig.world->open_count() == opens && s.output_restarts == before.output_restarts);
    CHECK(s.placements == before.placements && s.start_number == before.start_number);
    CHECK(s.lost_frames == before.lost_frames && s.late_frames == before.late_frames);
    CHECK(s.missed_frames == before.missed_frames);
    CHECK(rig.driver->published().size() == 1);
}

// Many changes, and calls from several threads. The sound stays in place.
void many_changes() {
    Rig rig;
    CHECK(rig.router->start() == VSPK_OK);
    rig.driver->play(Signal::kConstant);
    EVENTUALLY(rig.router->status().playing);
    constexpr int kThreads = 3, kChanges = 12;
    std::vector<Seen> seen(kThreads * kChanges);
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; t++)
        threads.emplace_back([&, t] {
            for (int i = 0; i < kChanges; i++) {
                rig.router->set_processor(make(seen[static_cast<std::size_t>(t * kChanges + i)],
                                               0.1f * static_cast<float>(1 + (i + t) % 5)));
                if (i % 4 == 0) usleep(20000);
            }
        });
    for (std::thread &thread : threads) thread.join();
    CHECK(rig.router->status().output_restarts == 0);
    CHECK(std::count_if(seen.begin(), seen.end(), [](const Seen &s) { return !s.destroyed; }) == 1);
    rig.router->set_processor(nullptr);
    for (const Seen &s : seen) CHECK(s.destroyed && !s.wrong && s.prepared == 1);
    EVENTUALLY(plays_constant(rig, 0.5f));
}

// "If the latency differs, the change goes through a rebuilt output instead."
void another_latency() {
    Rig rig;
    CHECK(rig.router->start() == VSPK_OK);
    play_constant(rig, 0.5f);
    Seen seen;
    rig.router->set_processor(make(seen, 0.25f, 40));
    EVENTUALLY(rig.driver->config().latency_frames == kTarget + kTiming.latency + 40);
    EVENTUALLY(rig.runs() && plays_constant(rig, 0.25f));
    CHECK(rig.router->status().output_restarts == 1 && rig.world->open_count() == 2);
    CHECK(rig.router->status().reported_latency_frames == kTarget + kTiming.latency + 40);
    CHECK(seen.prepared == 1);  // not again for the new output
    const vspk_status s = rig.router->status();
    CHECK(s.target_latency_frames == kTarget && s.late_frames == 0 && s.lost_frames == 0);

    // While it is stopped it holds from the next start on.
    rig.router->stop();
    Seen other;
    rig.router->set_processor(make(other, 0.3f, 50));
    CHECK(seen.destroyed && !seen.wrong && other.prepared == 0);
    CHECK(rig.router->start() == VSPK_OK);
    CHECK(rig.router->status().reported_latency_frames == kTarget + kTiming.latency + 50);
}

// "Until they are ready the output plays silence, and the control loop goes on."
void slow_preparation() {
    Rig rig;
    Seen seen;
    rig.router->set_processor(make(seen, 0.25f, 40));
    seen.hold = true;
    CHECK(rig.router->start() == VSPK_OK);  // after 2 s
    CHECK(rig.runs() && !rig.driver->config().configured);
    {
        Liveness liveness(rig);
        liveness.watch(2.5);
        liveness.check();
    }
    CHECK(rig.world->last_frame() == std::make_pair(0.0f, 0.0f) && seen.processed == 0);
    seen.hold = false;
    EVENTUALLY(rig.driver->config().latency_frames == kTarget + kTiming.latency + 40);
    play_constant(rig, 0.25f);

    // Another rate, during a sound.
    seen.hold = true;
    rig.world->set_rate("a", 44100);
    EVENTUALLY(rig.world->open_count() == 2 && rig.runs());
    sleep_seconds(0.3);
    CHECK(rig.driver->config().output_rate == 48000);
    CHECK(rig.world->last_frame() == std::make_pair(0.0f, 0.0f));
    // Two more changes of the rate, before the first is ready.
    rig.world->set_rate("a", 96000);
    EVENTUALLY(rig.world->open_count() == 3 && rig.runs());
    seen.hold = false;
    EVENTUALLY(rig.driver->config().output_rate == 96000 && seen.rate == 96000);
    EVENTUALLY(plays_constant(rig, 0.25f));
    CHECK(!seen.wrong);

    // A change while the old one is being prepared: that ends before the call returns.
    seen.hold = true;
    rig.world->set_rate("a", 48000);
    EVENTUALLY(rig.world->open_count() == 4 && rig.runs());
    Call call([&] {
        rig.router->set_processor(nullptr);
        CHECK(seen.destroyed);
        return VSPK_OK;
    });
    sleep_seconds(0.2);
    CHECK(!call.returned());
    seen.hold = false;
    CHECK(call.result() == VSPK_OK);
    EVENTUALLY(rig.driver->config().output_rate == 48000 &&
               rig.driver->config().latency_frames == kTarget + kTiming.latency);
    EVENTUALLY(plays_constant(rig, 0.5f));
}

// start() waits for the processor, also if the output is looked at again meanwhile. Whoever asks after it gets the
// whole latency.
void starts_idle_when_ready() {
    Rig rig(Mode{VSPK_MODE_ON_DEMAND, 0});
    Seen seen;
    seen.hold = true;
    rig.router->set_processor(make(seen, 0.25f, 40));
    Call call([&] { return rig.router->start(); });
    EVENTUALLY(rig.state() == VSPK_STATE_IDLE);
    sleep_seconds(1.3);  // it looks once a second
    CHECK(!call.returned());
    seen.hold = false;
    CHECK(call.result() == VSPK_OK);
    CHECK(rig.router->status().reported_latency_frames == kTarget + kTiming.latency + 40);
}

// While the output is off, a change is published at once and opens nothing. A processor that has played
// is prepared again right away, so that the next sound need not wait for it.
void while_idle() {
    Rig rig(Mode{VSPK_MODE_ON_DEMAND, 0});
    Seen seen;
    CHECK(rig.router->start() == VSPK_OK);
    CHECK(rig.state() == VSPK_STATE_IDLE);
    rig.router->set_processor(make(seen, 0.25f, 40, 0.3));
    EVENTUALLY(rig.driver->config().latency_frames == kTarget + kTiming.latency + 40);
    CHECK(rig.world->open_count() == 0 && rig.router->status().output_restarts == 0);
    for (int sound = 1; sound <= 2; sound++) {
        CHECK(seen.prepared == sound);
        const std::size_t from = rig.world->all_samples().size();
        rig.driver->play(Signal::kConstant);
        rig.world->use(true);
        EVENTUALLY(rig.world->all_samples().size() > from && plays_constant(rig, 0.25f));
        const std::vector<float> all = rig.world->all_samples();
        // At once, not after a fade from silence.
        std::size_t first = from;
        while (all[first] == 0) first += 2;
        CHECK(near(all[first], left_of(0.25f)));
        rig.driver->play(Signal::kNone);
        rig.world->use(false);
        EVENTUALLY(rig.state() == VSPK_STATE_IDLE && seen.prepared == sound + 1);
    }
    CHECK(rig.driver->published().size() == 2 && !seen.wrong);
}

// An output that makes no callbacks cannot fade; one that is missing or asleep has nothing to change.
void without_callbacks() {
    Rig rig;
    CHECK(rig.router->start() == VSPK_OK);
    play_constant(rig, 0.5f);
    Seen first, second, third;
    rig.world->stall();
    rig.router->set_processor(make(first, 0.25f));
    EVENTUALLY(rig.runs() && plays_constant(rig, 0.25f));

    rig.world->remove("a");
    EVENTUALLY(rig.state() == VSPK_STATE_MISSING);
    const std::uint64_t begun = now();
    rig.router->set_processor(make(second, 0.3f, 40));
    CHECK(seconds_since(begun) < 1 && first.destroyed && !first.wrong);
    rig.world->add("a", 48000, kTiming);
    EVENTUALLY(rig.runs() && plays_constant(rig, 0.3f));

    // The router is destroyed during a change.
    third.hold = true;
    Call call([&] {
        rig.router->set_processor(make(third, 0.4f));
        return VSPK_OK;
    });
    sleep_seconds(0.1);
    std::thread release([&] {
        sleep_seconds(0.3);
        third.hold = false;
    });
    rig.router->stop();
    CHECK(call.result() == VSPK_OK);
    release.join();
    CHECK(second.destroyed && !second.wrong);
    rig.destroy();
    CHECK(third.destroyed && !third.wrong);
}

// ---- Levels

void levels() {
    Rig rig;
    float taken[vspk::kLevels];
    CHECK(rig.router->start() == VSPK_OK);
    play_constant(rig, 0.5f);
    rig.router->take_levels(taken);
    sleep_seconds(0.1);
    rig.router->take_levels(taken);
    for (std::uint32_t c = 0; c < VSPK_CHANNELS; c++) CHECK(taken[c] == constant(c));
    const auto [l, r] = rig.world->last_frame();
    CHECK(taken[8] == l && taken[9] == r);
    // With the volume, but not in what comes in.
    rig.driver->set_volume(1, true);
    EVENTUALLY(rig.world->last_frame() == std::make_pair(0.0f, 0.0f));
    rig.router->take_levels(taken);
    sleep_seconds(0.1);
    rig.router->take_levels(taken);
    CHECK(taken[7] == constant(7) && taken[8] == 0 && taken[9] == 0);
    rig.driver->play(Signal::kNone);
    EVENTUALLY(!rig.router->status().playing);
    sleep_seconds(0.4);  // the end of the sound was written ahead
    // Reading resets them.
    for (int i = 0; i < 2; i++) rig.router->take_levels(taken);
    sleep_seconds(0.1);
    rig.router->take_levels(taken);
    for (const float level : taken) CHECK(level == 0);
}

// ---- Waiting

void waits_for_the_output() {
    for (const vspk_mode mode : {VSPK_MODE_ALWAYS, VSPK_MODE_ON_DEMAND}) {
        Rig rig(Mode{mode, 0, {}, true});
        rig.world->remove("a");
        const std::uint64_t begun = now();
        CHECK(rig.router->start() == VSPK_OK);
        CHECK(seconds_since(begun) < 1);
        CHECK(rig.state() == VSPK_STATE_MISSING && rig.router->status().attached);
        CHECK(!rig.driver->config().configured);
        CHECK(rig.driver->status().state == VSPK_OUTPUT_MISSING);
        {
            Liveness liveness(rig);
            liveness.watch(2.5);
            liveness.check(false);
        }
        CHECK(rig.log.count(VSPK_ROUTER_EVENT_ERROR) == 0);
        rig.world->add("a", 44100, kTiming);
        EVENTUALLY(rig.driver->config().output_rate == 44100);
        const vspk_state wanted =
            mode == VSPK_MODE_ALWAYS ? VSPK_STATE_RUNNING : VSPK_STATE_IDLE;
        EVENTUALLY(rig.state() == wanted);
        rig.driver->play(Signal::kNumbers);
        rig.world->use(true);
        EVENTUALLY(rig.runs() && rig.driver->rate() == 44100);
        rig.check_sound();
        CHECK(rig.router->status().output_restarts == 0);
        // What cannot be used is not waited for.
        rig.router->stop();
        locked(rig, [](World &w) { w.refused.insert("a"); });
        CHECK(rig.router->start() == VSPK_ERROR_DEVICE_REFUSED);
        rig.check_stopped();
    }
}

void waits_for_another_router() {
    Rig rig(Mode{VSPK_MODE_ALWAYS, 0, {}, true});
    vspk_attachment other;
    CHECK(vspk_client_attach(rig.broker.service.c_str(), VSPK_ROLE_ROUTER, 2000, &other) == 0);
    CHECK(rig.router->start() == VSPK_OK);
    CHECK(rig.state() == VSPK_STATE_BUSY && !rig.router->status().attached);
    CHECK(rig.world->open_count() == 0);
    sleep_seconds(1.5);
    CHECK(rig.state() == VSPK_STATE_BUSY && rig.world->open_count() == 0);
    // Settings are accepted meanwhile.
    rig.world->add("b", 48000, kOtherTiming);
    CHECK(rig.router->set_output("b") == VSPK_OK);
    CHECK(rig.router->set_output("c") == VSPK_ERROR_DEVICE_NOT_FOUND);
    rig.router->set_processor(nullptr);
    std::uint64_t begun = now();
    vspk_client_detach(&other);
    EVENTUALLY(rig.runs());
    CHECK(seconds_since(begun) < 5 && rig.world->opened_uid() == "b");
    CHECK(rig.log.count(VSPK_ROUTER_EVENT_ERROR) == 0);

    // One that is just leaving does not cost more than a moment.
    rig.router->stop();
    EVENTUALLY(!rig.driver->has_router());
    CHECK(vspk_client_attach(rig.broker.service.c_str(), VSPK_ROLE_ROUTER, 2000, &other) == 0);
    std::thread leaver([&] {
        sleep_seconds(0.1);
        vspk_client_detach(&other);
    });
    begun = now();
    CHECK(rig.router->start() == VSPK_OK);
    EVENTUALLY(rig.runs());
    CHECK(seconds_since(begun) < 1);
    leaver.join();

    // Stopped while it waits.
    rig.router->stop();
    CHECK(vspk_client_attach(rig.broker.service.c_str(), VSPK_ROLE_ROUTER, 2000, &other) == 0);
    CHECK(rig.router->start() == VSPK_OK);
    CHECK(rig.state() == VSPK_STATE_BUSY);
    rig.router->stop();
    CHECK(rig.state() == VSPK_STATE_STOPPED);
    CHECK(rig.world->outputs == 0);
    vspk_client_detach(&other);
}

// Without the flag nothing has changed.
void fails_without_the_flag() {
    Rig rig;
    vspk_attachment other;
    CHECK(vspk_client_attach(rig.broker.service.c_str(), VSPK_ROLE_ROUTER, 2000, &other) == 0);
    CHECK(rig.router->start() == VSPK_ERROR_BUSY);
    CHECK(rig.state() == VSPK_STATE_STOPPED);
    vspk_client_detach(&other);
    EVENTUALLY(!rig.driver->has_router());
    rig.world->remove("a");
    CHECK(rig.router->start() == VSPK_ERROR_DEVICE_NOT_FOUND);
    rig.check_stopped();
}

const std::vector<List> kLists = {
    {"", {{"fades", fades_during_a_sound}, {"latency", another_latency}, {"levels", levels}}},
    {"", {{"many", many_changes}, {"idle", while_idle}, {"start", starts_idle_when_ready}}},
    {"", {{"slow", slow_preparation}}},
    {"", {{"silent", without_callbacks}, {"flag", fails_without_the_flag}}},
    {"", {{"missing", waits_for_the_output}}},
    {"", {{"busy", waits_for_another_router}}},
};

}  // namespace

int main(int argc, char **argv) { return run_scenarios(argc, argv, kLists); }
