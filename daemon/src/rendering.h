// SPDX-License-Identifier: BSL-1.0
//
// Connects the binaural rendering with the router (docs/SPEC.md 5.5 and 5.9).
#pragma once

#include <functional>
#include <memory>
#include <string>

#include "messages.h"
#include "render_settings.h"
#include "vspk/router.h"

namespace vspk {

// Hears what is rendered with, and why that is less than the settings ask for (else empty). Comes on any
// queue, whenever it changes.
using RenderingUsed = std::function<void(vspk_rendering used, const std::string &error)>;

// Gives a router its processor. The responses belong to a rate, so the processor builds them when the
// router prepares it for one: meanwhile the old processor plays on or, at a new rate, there is silence.
// Every processor has the same latency, so that a change does not need a new output.
//
// If the chosen HRTF cannot be used it takes the shipped one, with the values that belong to that, and
// if that fails too, the downmix.
class Rendering {
public:
    // The directories with the HRTFs: the shipped one and the imported ones.
    Rendering(std::string shipped, std::string imported);
    ~Rendering();
    Rendering(const Rendering &) = delete;
    Rendering &operator=(const Rendering &) = delete;

    // For one router at a time, not started yet or running; it has to be destroyed before this. Waits
    // as long as vspk_router_set_processor. `used` is also called later, but not after the next call
    // of this function has returned, nor when the router is gone.
    void apply(vspk_router *router, const Settings &settings, RenderingUsed used);

private:
    class ChosenProcessor;

    const std::string shipped_, imported_;
    std::unique_ptr<ChosenProcessor> processor_;  // that the router uses
};

// What the values of an HRTF mean for the IR builder.
RenderSettings render_settings(const HrtfValues &values);

}  // namespace vspk
