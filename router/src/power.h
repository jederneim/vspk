// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <functional>
#include <memory>

namespace vspk {

// Sleep and wake, and whether audio can run at all. None of its functions waits for the audio
// system. power.cpp implements it; the tests have their own.
class PowerSystem {
public:
    virtual ~PowerSystem() = default;

    // on_sleep: the system is about to sleep and waits (up to 30 s) until allow_sleep() is called
    // with the same token. on_wake: it is fully awake again. They come on any thread. Empty
    // functions end this: when the call returns, neither runs nor will run.
    virtual void watch(std::function<void(long)> on_sleep, std::function<void()> on_wake) = 0;
    virtual void allow_sleep(long token) = 0;

    // Whether outputs can run: not in a dark wake (F-30).
    virtual bool audio_available() = 0;
};

std::unique_ptr<PowerSystem> make_power_system();

}  // namespace vspk
