// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <dispatch/dispatch.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "audio_queue.h"
#include "audio_system.h"
#include "broker_link.h"
#include "clock_control.h"
#include "downmix.h"
#include "power.h"
#include "renderer.h"
#include "vspk/router.h"

namespace vspk {

// The router (docs/SPEC.md 5): attaches, plays the ring on the output, keeps the clocks together.
//
// Threads:
// - All state belongs to the serial control queue. It never waits for the audio system.
// - Every call into the audio system runs on the serial audio queue, which also owns output_. It may
//   block there for long (F-79). It sends its result to the control queue and never waits for it.
// - The public functions wait for the control queue, and start, stop and set_output also until the
//   audio queue has done its part.
// - The render callback uses renderer_ and recording_. The control queue changes them only while no
//   output runs: in the phases kClosed and kOpening.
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
    Router(Options options, std::unique_ptr<AudioSystem> audio, std::unique_ptr<PowerSystem> power,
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

    // What a public function waits for.
    class Completion;
    using Waiter = std::shared_ptr<Completion>;

    // The output's life. In the phases marked with * the audio queue is at work; its answer leads on.
    enum class Phase {
        kClosed,
        kOpening,   // * finds and opens the device
        kStarting,  // * renderer_ is ready, the output starts
        kOpen,      // started; plays, or should
        kClosing    // *
    };
    struct Opened {
        bool sleep_allowed = false;
        DeviceResult found = DeviceResult::kNotFound;
        bool open = false;
        OutputDevice device;
        OutputTiming timing;
    };

    // Control queue: start and stop
    void begin_start(const Waiter &waiter);
    void attach_and_open();
    void fail_start(vspk_result result);
    void stop_now();
    void finish_stop();
    void begin_set_output(const std::string &uid, const Waiter &waiter);

    // Control queue: the output
    bool may_play() const;
    void step();
    void renew(const std::string &reason);
    void open();
    void opened(const Opened &result);
    void started(bool ok);
    void await_callback(std::uint64_t number);
    void close();
    void closed();
    void open_failed(vspk_result result);
    void look();
    void looked(bool found, const OutputLook &now);
    void on_audio_changed();
    void on_sleep(long token);
    void on_wake();
    void allow_sleep();
    void check_stall();

    // Control queue: the rest
    void tick();
    void on_broker_event(bool gone);
    vspk_result attach();
    void attach_again();
    void check_rate_request();
    void publish_config();
    void notify();
    void update_clock();
    void update_report();
    void publish_status();
    void set_state(vspk_state state);
    void report_error(const std::string &message);
    void emit(vspk_event_type type, const std::string &message);
    vspk_status current_status() const;
    // Runs `work` on the audio queue and then `then` on the control queue.
    void ask_audio(std::function<void()> work, std::function<void()> then);
    // Runs it on the control queue after a while, unless this object has gone.
    void later(double seconds, std::function<void()> work);
    Processor &processor() { return processor_ ? *processor_ : downmix_; }

    // Events queue
    void hand_over_audio();
    bool on_events_queue() const { return dispatch_get_specific(this) != nullptr; }

    const Options options_;
    const std::unique_ptr<AudioSystem> audio_;  // audio queue
    const std::unique_ptr<PowerSystem> power_;
    const std::unique_ptr<OffsetStore> offsets_;
    const dispatch_queue_t control_;
    const dispatch_queue_t audio_queue_;
    const dispatch_queue_t events_;

    BrokerLink link_;
    dispatch_source_t timer_ = nullptr;  // while running
    bool running_ = false;
    bool closing_ = false;  // being destroyed
    std::uint64_t ticked_at_ = 0;
    std::uint64_t started_at_ = 0;
    std::string output_uid_;

    Waiter starting_;
    vspk_result start_result_ = VSPK_OK;
    std::vector<Waiter> stopping_;
    std::mutex set_output_lock_;  // one caller at a time, not used on the control queue
    Waiter switching_;            // to another output
    std::string old_uid_;         // where a failed switch goes back to

    Phase phase_ = Phase::kClosed;
    std::uint64_t opens_ = 0;    // tells the outputs apart
    std::string renew_;          // why the output must be replaced; empty = it need not
    std::string restart_reason_; // of the output that is being built, for the event
    bool announce_ = false;      // the event is still to be sent
    bool blocked_ = false;       // the last attempt failed; the next tick or change tries again
    std::optional<vspk_result> close_error_;  // what the output is being closed for
    bool look_running_ = false;
    bool look_again_ = false;
    std::optional<OutputLook> bad_timing_;    // what the output was last rebuilt for in vain
    bool timing_differs_ = false;  // from timing_, at the last look
    int jobs_ = 0;               // on the audio queue
    std::uint64_t job_since_ = 0;
    bool no_answer_reported_ = false;  // since the last answer
    bool asleep_ = false;        // from "will sleep" until "has woken up"
    std::optional<long> sleep_token_;  // the system waits for allow_sleep()
    std::uint64_t seen_request_ = 0;   // of a client for a rate
    std::uint32_t asked_rate_ = 0;     // of the output, not yet seen there; 0 = none
    std::uint64_t asked_at_ = 0;       // host time
    std::shared_ptr<SharedMemory> memory_;  // that the renderer uses
    std::shared_ptr<int> alive_ = std::make_shared<int>(0);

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
    std::uint64_t opened_at_ = 0;  // host time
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
    bool was_unavailable_ = false;  // system audio, since the last callback
    bool available_seen_ = false;   // and is available again
    std::uint64_t seen_start_ = 0;
    std::uint64_t seen_placement_ = 0;
    std::uint64_t recording_lost_ = 0;  // of earlier recordings_

    std::shared_ptr<AudioQueue> recording_;  // null without on_audio
    std::shared_ptr<AudioQueue> handing_over_;  // events queue
    dispatch_source_t audio_timer_ = nullptr;

    Renderer renderer_;
    std::unique_ptr<Output> output_;  // audio queue
};

}  // namespace vspk
