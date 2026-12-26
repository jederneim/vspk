// SPDX-License-Identifier: BSL-1.0
#pragma once

#include "audio_system.h"

namespace vspk {

// Plays through AUHAL. Has no state of its own, so any thread may use it.
class CoreAudioSystem final : public AudioSystem {
public:
    CoreAudioSystem();
    std::vector<OutputDevice> outputs() override;
    DeviceResult find(const std::string &uid, OutputDevice *out) override;
    bool look(const std::string &uid, std::uint32_t *id, std::uint32_t *rate) override;
    std::unique_ptr<Output> open(const OutputDevice &device, OutputClient *client) override;
    bool available() override;
    bool allow_sleep() override;
};

// Rates to offer for an output (at most VSPK_MAX_RATES): those it names, the usual ones within its
// ranges, and always the current one. Ascending.
struct RateRange {
    double minimum;
    double maximum;
};
std::vector<std::uint32_t> offered_rates(const std::vector<RateRange> &ranges,
                                         std::uint32_t current);

// The whole number a nominal rate stands for, 0 if the protocol has no room for it.
std::uint32_t usable_rate(double rate);

// Source channel for each channel of the device: 0 and 1 on the preferred ones, else -1 (silence).
// Empty if the device has no two channels; the audio system then decides. `preferred` counts from 1.
std::vector<std::int32_t> stereo_channel_map(std::uint32_t channels,
                                             const std::uint32_t preferred[2]);

}  // namespace vspk
