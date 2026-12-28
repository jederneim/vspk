// SPDX-License-Identifier: BSL-1.0
//
// A Router in the world of fakes.h, what its callbacks were given, and the main function of the
// tests that are made of scenarios.
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "fakes.h"
#include "latency.h"
#include "offset_store.h"
#include "router.h"

namespace fake {

inline constexpr vspk::OutputTiming kTiming = {512, 73, 31};
inline constexpr std::uint32_t kMargin = 256;
inline constexpr std::uint32_t kTarget = 2 * 512 + 73 + kMargin;
inline constexpr vspk::OutputTiming kOtherTiming = {256, 100, 7};
inline constexpr std::uint32_t kOtherTarget = 2 * 256 + 100 + kMargin;

struct Event {
    vspk_event_type type;
    std::string message;
    vspk_status status;
    std::uint64_t at;
};

// What the callbacks were given.
struct Log {
    std::mutex lock;
    std::vector<Event> events;
    std::vector<float> audio;
    std::uint32_t last_rate = 0;
    std::atomic<bool> inside{false};
    std::atomic<bool> closed{false};  // no callback may come now
    std::function<void(const Event &)> on_event;
    std::function<void()> on_audio;

    std::size_t frames() {
        const std::lock_guard guard(lock);
        return audio.size() / 2;
    }
    int count(vspk_event_type type) {
        const std::lock_guard guard(lock);
        int n = 0;
        for (const Event &e : events) n += e.type == type;
        return n;
    }
    bool saw_state(vspk_state state) {
        const std::lock_guard guard(lock);
        for (const Event &e : events)
            if (e.type == VSPK_ROUTER_EVENT_STATE && e.status.state == state) return true;
        return false;
    }
    // Callbacks come one after the other, and none after the end.
    void enter() { CHECK(!closed && !inside.exchange(true)); }
    void leave() { CHECK(inside.exchange(false) && !closed); }
};

// When the output runs.
struct Mode {
    vspk_mode mode = VSPK_MODE_ALWAYS;
    double hold = vspk::kDefaultHoldSeconds;
    std::vector<std::string> apps = {};
    bool wait = false;  // for the output, and for another router to go away
};

struct Rig {
    explicit Rig(Mode m) : Rig(true, true, nullptr, std::move(m)) {}
    explicit Rig(bool with_broker = true, bool record = true,
                 std::unique_ptr<vspk::OffsetStore> offsets = nullptr, Mode m = {})
        : mode(std::move(m)) {
        world->add("a", 48000, kTiming);
        if (with_broker) {
            broker.start();
            driver = std::make_unique<Driver>(broker.service);
            driver->watch(world);
            EVENTUALLY(driver->attached());
        }
        make(record, vspk::kDefaultDownmixGain, std::move(offsets));
    }
    ~Rig() { destroy(); }

    // Also after destroy(), for another router in the same world.
    void make(bool record = true, float gain = vspk::kDefaultDownmixGain,
              std::unique_ptr<vspk::OffsetStore> offsets = nullptr) {
        log.closed = false;
        vspk::Router::Options options;
        options.output_uid = "a";
        options.margin_frames = kMargin;
        options.gain = gain;
        options.mode = mode.mode;
        options.hold_seconds = mode.hold;
        options.apps = mode.apps;
        options.wait = mode.wait;
        options.service = broker.service;
        options.on_event = [this](vspk_event_type type, const std::string &message,
                                  const vspk_status &status) {
            log.enter();
            const Event event = {type, message, status, now()};
            {
                const std::lock_guard guard(log.lock);
                log.events.push_back(event);
            }
            if (log.on_event) log.on_event(event);
            log.leave();
        };
        if (record) {
            options.on_audio = [this](const float *stereo, std::size_t frames, std::uint32_t rate) {
                log.enter();
                if (log.on_audio) log.on_audio();
                {
                    const std::lock_guard guard(log.lock);
                    log.audio.insert(log.audio.end(), stereo, stereo + 2 * frames);
                    log.last_rate = rate;
                }
                log.leave();
            };
        }
        router = std::make_unique<vspk::Router>(std::move(options),
                                                std::make_unique<FakeAudio>(world),
                                                std::make_unique<FakePower>(world),
                                                std::make_unique<FakeApps>(world),
                                                std::move(offsets));
    }
    void destroy() {
        router.reset();
        log.closed = true;
        CHECK(world->outputs == 0 && world->threads == 0);
    }

    vspk_state state() { return router->status().state; }
    bool runs() {
        const vspk_status s = router->status();
        return s.state == VSPK_STATE_RUNNING && s.attached;
    }
    void check_stopped() {
        const vspk_status s = router->status();
        CHECK(s.state == VSPK_STATE_STOPPED && !s.attached && !s.playing);
        CHECK(world->outputs == 0 && world->threads == 0);
        if (driver) EVENTUALLY(!driver->has_router());
    }

    // The sound that plays from now on is complete and at the right time.
    void check_sound(double seconds = 0.4) {
        const std::uint64_t begun = now();
        std::size_t from = 0;
        for (;;) {
            from = world->block_count();
            sleep_seconds(seconds);
            const Heard heard = listen(*world, *driver, from);
            const double target = router->status().target_latency_frames;
            if (heard.frames > 1000 && heard.jumps == 0 &&
                std::fabs(heard.min_latency - target) <= 2 &&
                std::fabs(heard.max_latency - target) <= 2)
                return;
            if (seconds_since(begun) > 15) {
                std::fprintf(stderr, "%llu frames, %d jumps, latency %f to %f, target %f\n",
                             heard.frames, heard.jumps, heard.min_latency, heard.max_latency,
                             target);
                CHECK(seconds_since(begun) <= 15);
            }
        }
    }

    const Mode mode;  // that make() begins with
    Broker broker;
    std::shared_ptr<World> world = std::make_shared<World>();
    std::unique_ptr<Driver> driver;
    Log log;
    std::unique_ptr<vspk::Router> router;
};

inline bool near(float a, float b) { return std::fabs(a - b) < 1e-5f; }

inline bool plays_constant(Rig &rig, float gain) {
    const auto [l, r] = rig.world->last_frame();
    const float side = 0.70710678f;
    return near(l, gain * (constant(0) + side * (constant(2) + constant(4) + constant(6)))) &&
           near(r, gain * (constant(1) + side * (constant(2) + constant(5) + constant(7))));
}

// ---- Tools

template <typename Change>
inline void locked(Rig &rig, Change change) {
    const std::lock_guard guard(rig.world->lock);
    change(*rig.world);
}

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

// Saved clock offsets, by UID and rate.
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

// ---- Scenarios

struct Scenario {
    const char *name;
    void (*run)();
};
// Runs in a thread of its own, to save time; there is little to do in all of them.
struct List {
    std::string group;  // the name of all lists that a CTest entry runs together
    std::vector<Scenario> scenarios;
    bool alone = false;  // runs only by name
};

// Of this thread.
inline thread_local const char *running_scenario = nullptr;

//   TEST TEST_BROKER [SCENARIO or GROUP]
inline int run_scenarios(int argc, char **argv, const std::vector<List> &lists) {
    CHECK(argc == 2 || argc == 3);
    Broker::executable = argv[1];
    setvbuf(stdout, nullptr, _IOLBF, 0);
    const std::string only = argc == 3 ? argv[2] : "";
    std::atomic<int> count{0};
    std::vector<std::thread> threads;
    // A failed CHECK exits in its own thread.
    atexit([] {
        if (running_scenario) std::fprintf(stderr, "failed: %s\n", running_scenario);
    });
    for (const List &list : lists) {
        threads.emplace_back([&list, &only, &count] {
            for (const Scenario &scenario : list.scenarios) {
                if (only.empty() ? list.alone : only != list.group && only != scenario.name)
                    continue;
                count++;
                const std::uint64_t begun = now();
                running_scenario = scenario.name;
                scenario.run();
                running_scenario = nullptr;
                std::printf("ok   %-18s %.1f s\n", scenario.name, seconds_since(begun));
            }
        });
    }
    for (std::thread &thread : threads) thread.join();
    CHECK(count > 0);
    return 0;
}

}  // namespace fake
