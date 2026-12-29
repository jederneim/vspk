// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <memory>

#include "audio_system.h"

namespace vspk {

// Plays through AUHAL. One thread at a time, as its listeners follow the devices.
class CoreAudioSystem final : public AudioSystem {
public:
    // buffer: the IO buffer that this process wants on the device it looks for, at the device's rate and as far as
    // the device allows it. margin_frames is the rest of the latency target.
    explicit CoreAudioSystem(BufferChoice buffer = {}, std::uint32_t margin_frames = 0);
    ~CoreAudioSystem() override;
    std::vector<OutputDevice> outputs() override;
    DeviceResult find(const std::string &uid, OutputDevice *out) override;
    bool look(const std::string &uid, OutputLook *out) override;
    bool set_rate(std::uint32_t id, std::uint32_t rate) override;
    bool in_use() override;
    void watch(std::function<void()> changed) override;
    std::unique_ptr<Output> open(const OutputDevice &device, OutputClient *client) override;
    bool allow_sleep() override;

private:
    class Listeners;
    std::uint64_t epoch() const;
    void follow(std::uint32_t id);
    void choose_buffer(std::uint32_t id, std::uint32_t rate);

    const BufferChoice buffer_;
    const std::uint32_t margin_frames_;
    // The last device that was asked for a size, and what it made of it: it is not asked again for that.
    std::uint32_t asked_id_ = 0;
    std::uint32_t asked_frames_ = 0;
    std::uint64_t asked_epoch_ = 0;
    std::uint32_t given_frames_ = 0;
    std::unique_ptr<Listeners> listeners_;  // null before watch()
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
