// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <dispatch/dispatch.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "audio_queue.h"
#include "audio_system.h"
#include "broker_link.h"
#include "clock_control.h"
#include "downmix.h"
#include "renderer.h"
#include "vspk/router.h"

namespace vspk {

// The router (docs/SPEC.md 5): attaches, plays the ring on the output, keeps the clocks together.
//
// Threads:
// - All state belongs to the serial control queue; the public functions wait for it.
// - The render callback uses renderer_ and recording_. They change only while no output exists.
// - Events and recorded audio go out on the events queue, which never waits for the control queue
//   itself; a callback may.
class Router final : private OutputClient {
public:
    struct Options {
        std::string output_uid;
        std::uint32_t margin_frames = 0;
        float gain = kDefaultDownmixGain;
        std::string service;  // of the broker
        std::function<void(vspk_event_type, const std::string &, const vspk_status &)> on_event;
        std::function<void(const float *, std::size_t, std::uint32_t)> on_audio;
    };

    // The offsets may be null.
    Router(Options options, std::unique_ptr<AudioSystem> audio,
           std::unique_ptr<OffsetStore> offsets);
    ~Router() override;  // not on one of the queues
    Router(const Router &) = delete;
    Router &operator=(const Router &) = delete;

    vspk_result start();
    void stop();
    vspk_result set_output(const std::string &uid);
    // Null = the downmix. The old one is destroyed when nothing uses it any more.
    vspk_result set_processor(std::unique_ptr<Processor> processor);
    vspk_status status();

private:
    // Render thread
    void render(const OutputTime &time, float *out, std::uint32_t frames) VSPK_REALTIME override;

    // Control queue
    vspk_result start_now();
    void stop_now();
    void tick();
    void on_broker_event(bool gone);
    vspk_result attach();
    bool attach_again();
    void detach();
    vspk_result build(const OutputDevice &device);
    void close_output();
    void rebuild(const std::string &reason);
    void check_output();
    bool wait_for_callbacks();
    void publish_config();
    void notify();
    void update_clock();
    void update_report();
    void publish_status();
    void set_state(vspk_state state);
    void report_error(const std::string &message);
    void emit(vspk_event_type type, const std::string &message);
    vspk_status current_status() const;
    Processor &processor() { return processor_ ? *processor_ : downmix_; }

    // Events queue
    void hand_over_audio();
    bool on_events_queue() const { return dispatch_get_specific(this) != nullptr; }

    const Options options_;
    const std::unique_ptr<AudioSystem> audio_;
    const std::unique_ptr<OffsetStore> offsets_;
    const dispatch_queue_t control_;
    const dispatch_queue_t events_;

    BrokerLink link_;
    dispatch_source_t timer_ = nullptr;  // while running
    bool running_ = false;
    bool closing_ = false;  // being destroyed
    std::uint64_t ticked_at_ = 0;
    std::uint64_t started_at_ = 0;
    std::string output_uid_;

    Downmix downmix_;
    std::unique_ptr<Processor> processor_;
    ClockControl clock_;
    ClockStatus clock_status_;
    vspk_record_writer config_writer_{};
    vspk_config published_{};
    bool notify_pending_ = false;

    // The output, or what is known of the last one
    OutputDevice device_;
    OutputTiming timing_;
    std::uint32_t target_ = 0;
    std::uint32_t reported_ = 0;
    vspk_state state_ = VSPK_STATE_STOPPED;
    std::uint64_t restarts_ = 0;
    bool built_ = false;  // since start()
    std::string last_error_;
    RenderReport report_;
    std::uint64_t seen_callbacks_ = 0;
    bool config_due_ = false;  // to be published when the output plays
    std::uint64_t seen_callbacks_at_ = 0;  // host time
    std::uint64_t seen_start_ = 0;
    std::uint64_t seen_placement_ = 0;
    std::uint64_t recording_lost_ = 0;  // of earlier recordings_

    std::shared_ptr<AudioQueue> recording_;  // null without on_audio
    std::shared_ptr<AudioQueue> handing_over_;  // events queue
    dispatch_source_t audio_timer_ = nullptr;

    Renderer renderer_;
    // Last, so that it is destroyed, and with it the callback, before what it uses.
    std::unique_ptr<Output> output_;
};

}  // namespace vspk
