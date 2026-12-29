// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "vspk/control.h"

namespace vspk {

// The speaker setup that macOS keeps for Virtual Speakers and that people change in Audio MIDI Setup (docs/SPEC.md 11,
// F-140), as any client of the audio system sees it. One thread at a time. Every call may block, as long as the audio
// system does not answer (F-79).
class SpeakerSetup {
public:
    SpeakerSetup();
    ~SpeakerSetup();
    SpeakerSetup(const SpeakerSetup &) = delete;
    SpeakerSetup &operator=(const SpeakerSetup &) = delete;

    // From now on `changed` is called on any thread, and possibly without a reason, when read() may give something new.
    // An empty function ends this: when the call returns, it does not run any more.
    void watch(std::function<void()> changed);
    // Unknown while Virtual Speakers is hidden, too.
    vspk_speaker_setup read();
    // Sets "7.1 Rear Surround".
    vspk_result reset();

private:
    class Listeners;
    std::unique_ptr<Listeners> listeners_;  // null before watch()
};

// What Audio MIDI Setup calls the setup with these labels (AudioChannelLabel) of the channels.
vspk_speaker_setup speaker_setup_of(const std::vector<std::uint32_t> &labels);

}  // namespace vspk
