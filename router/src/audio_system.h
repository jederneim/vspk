// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "buffer_size.h"
#include "output_time.h"
#include "realtime.h"

// What the router needs from the audio system. core_audio.h implements it; the tests have one that
// needs no hardware. Everything here may block, for half a minute if the audio system does not answer
// (F-79). The router therefore calls it on a queue of its own, one call at a time.

namespace vspk {

// In frames at the device's rate.
struct OutputTiming {
    std::uint32_t buffer_frames = 0;
    std::uint32_t safety_offset = 0;
    std::uint32_t latency = 0;  // of the device and its stream, after the presentation time
    friend bool operator==(const OutputTiming &, const OutputTiming &) = default;
};

struct OutputDevice {
    std::uint32_t id = 0;  // changes when the device comes back or the audio system restarts
    std::string uid;
    std::string name;
    std::uint32_t rate = 0;            // nominal; 0 if it is not a whole number that we can use
    std::vector<std::uint32_t> rates;  // offered, at most VSPK_MAX_RATES, `rate` among them
    bool has_input = false;
    BufferRange buffers;
    std::uint64_t epoch = 0;  // of the audio system: another one after it has restarted
};

// What can change under a running output.
struct OutputLook {
    std::uint32_t id = 0;
    std::uint32_t rate = 0;  // 0 if find() has to decide again
    std::uint64_t epoch = 0;
    OutputTiming timing;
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

    // Cheap, for looking every second: what find() and open() would give now, or false if there is
    // no such device.
    virtual bool look(const std::string &uid, OutputLook *out) = 0;

    // Sets the nominal rate of the device for everybody. True means that the device has been asked:
    // the rate changes later, if at all. False: it refuses.
    virtual bool set_rate(std::uint32_t id, std::uint32_t rate) = 0;

    // Whether any process runs IO on Virtual Speakers. False if the device does not exist.
    virtual bool in_use() = 0;

    // From now on `changed` is called on any thread, and possibly without a reason, when look() or
    // find() may give something new for the device they were last called for, when in_use() may, or
    // when any device comes or goes. An empty function ends this: when the call returns, it does not
    // run any more.
    virtual void watch(std::function<void()> changed) = 0;

    // Null if that fails. The client must outlive the output.
    virtual std::unique_ptr<Output> open(const OutputDevice &device, OutputClient *client) = 0;

    // Lets the Mac fall asleep while this process plays (F-28).
    virtual bool allow_sleep() = 0;
};

}  // namespace vspk
