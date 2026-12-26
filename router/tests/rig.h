// SPDX-License-Identifier: BSL-1.0
//
// A Router in the world of fakes.h, what its callbacks were given, and the main function of the
// tests that are made of scenarios.
#pragma once

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <mutex>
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

struct Rig {
    explicit Rig(bool with_broker = true, bool record = true,
                 std::unique_ptr<vspk::OffsetStore> offsets = nullptr) {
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

//   TEST TEST_BROKER [SCENARIO or GROUP]
inline int run_scenarios(int argc, char **argv, const std::vector<List> &lists) {
    CHECK(argc == 2 || argc == 3);
    Broker::executable = argv[1];
    setvbuf(stdout, nullptr, _IOLBF, 0);
    const std::string only = argc == 3 ? argv[2] : "";
    std::atomic<int> count{0};
    std::vector<std::thread> threads;
    for (const List &list : lists) {
        threads.emplace_back([&list, &only, &count] {
            for (const Scenario &scenario : list.scenarios) {
                if (only.empty() ? list.alone : only != list.group && only != scenario.name)
                    continue;
                count++;
                const std::uint64_t begun = now();
                scenario.run();
                std::printf("ok   %-18s %.1f s\n", scenario.name, seconds_since(begun));
            }
        });
    }
    for (std::thread &thread : threads) thread.join();
    CHECK(count > 0);
    return 0;
}

}  // namespace fake
