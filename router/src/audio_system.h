// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "output_time.h"
#include "realtime.h"

// What the router needs from the audio system. core_audio.h implements it; the tests have one that
// needs no hardware. Everything here is called on the router's control thread and may block, except
// where it says so.

namespace vspk {

struct OutputDevice {
    std::uint32_t id = 0;  // changes when the device comes back or the audio system restarts
    std::string uid;
    std::string name;
    std::uint32_t rate = 0;            // nominal; 0 if it is not a whole number that we can use
    std::vector<std::uint32_t> rates;  // offered, at most VSPK_MAX_RATES, `rate` among them
    bool has_input = false;
};

// In frames at the device's rate.
struct OutputTiming {
    std::uint32_t buffer_frames = 0;
    std::uint32_t safety_offset = 0;
    std::uint32_t latency = 0;  // of the device and its stream, after the presentation time
};

class OutputClient {
public:
    virtual ~OutputClient() = default;
    // out: frames x 2, interleaved. On the realtime thread.
    virtual void render(const OutputTime &time, float *out,
                        std::uint32_t frames) VSPK_REALTIME = 0;
};

// An output that is ready to play at one rate. The destructor stops it.
class Output {
public:
    virtual ~Output() = default;
    virtual OutputTiming timing() const = 0;
    // Success does not mean that callbacks will come (F-30).
    virtual bool start() = 0;
    // When this returns no callback runs, and none will come before the next start().
    virtual void stop() = 0;
};

enum class DeviceResult { kOk, kNotFound, kRefused };

class AudioSystem {
public:
    virtual ~AudioSystem() = default;

    // Every output that find() accepts.
    virtual std::vector<OutputDevice> outputs() = 0;

    // Refused: Virtual Speakers, aggregates that contain it, devices without an output.
    virtual DeviceResult find(const std::string &uid, OutputDevice *out) = 0;

    // Cheap, for looking every second: the ID and the rate that find() would give, or false.
    virtual bool look(const std::string &uid, std::uint32_t *id, std::uint32_t *rate) = 0;

    // Null if that fails. The client must outlive the output.
    virtual std::unique_ptr<Output> open(const OutputDevice &device, OutputClient *client) = 0;

    // Whether outputs can run at all: not in a dark wake (F-30).
    virtual bool available() = 0;

    // Lets the Mac fall asleep while this process plays (F-28).
    virtual bool allow_sleep() = 0;
};

}  // namespace vspk
