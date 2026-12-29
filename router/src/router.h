// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <dispatch/dispatch.h>

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "apps.h"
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
// - Processors are prepared on the prepare queue, which nothing waits for either (SPEC 5.5).
// - The render callback uses renderer_ and recording_. The control queue changes them only while no
//   output runs: in the phases kClosed and kOpening.
// - Events and recorded audio go out on the events queue, which never waits for the control queue
//   itself; a callback may.
inline constexpr double kDefaultHoldSeconds = 10;

class Router final : private OutputClient {
public:
    struct Options {
        std::string output_uid;
        std::uint32_t margin_frames = 0;
        vspk_buffer buffer = VSPK_BUFFER_FRAMES;  // for the status; the audio system applies it
        float gain = kDefaultDownmixGain;
        vspk_mode mode = VSPK_MODE_ON_DEMAND;
        double hold_seconds = kDefaultHoldSeconds;
        std::vector<std::string> apps;  // bundle identifiers, for VSPK_MODE_APPS
        bool wait = false;  // start() succeeds without the output, and while another router is attached
        std::string service;  // of the broker
        std::function<void(vspk_event_type, const std::string &, const vspk_status &)> on_event;
        std::function<void(const float *, std::size_t, std::uint32_t)> on_audio;
    };

    // The offsets may be null.
    Router(Options options, std::unique_ptr<AudioSystem> audio, std::unique_ptr<PowerSystem> power,
           std::unique_ptr<AppSystem> apps, std::unique_ptr<OffsetStore> offsets);
    ~Router() override;  // not on one of the queues
    Router(const Router &) = delete;
    Router &operator=(const Router &) = delete;

    vspk_result start();
    void stop();
    vspk_result set_output(const std::string &uid);
    void set_mode(vspk_mode mode, std::vector<std::string> apps);
    void set_hold(double seconds);
    // Null = the downmix. When this returns, the old one has been destroyed.
    void set_processor(std::unique_ptr<Processor> processor);
    vspk_status status();
    void take_levels(float (&levels)[kLevels]) { renderer_.take_levels(levels); }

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

    // The output as it is while it is off.
    struct IdleLook {
        std::string uid;
        bool found = false;
        OutputLook now;
        bool changed = false;  // from what is known; then `device` has been looked up
        DeviceResult result = DeviceResult::kNotFound;
        OutputDevice device;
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
    bool demanded() const;
    void begin_demand();
    void update_demand();
    void end_hold_after(double seconds);
    void check_use();
    void watch_apps();
    void apps_known();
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
    bool adopt(const OutputDevice &device, const OutputTiming &timing);
    void enter_idle();
    void look_idle();
    void looked_idle(const IdleLook &result);
    void finish_idle_change(vspk_result result);
    void on_audio_changed();
    void on_sleep(long token);
    void on_wake();
    void allow_sleep();
    void check_stall();
    void check_pace();

    // Control queue: the processor
    void prepare(const std::shared_ptr<Processor> &processor, std::uint32_t rate,
                 std::function<void(std::uint32_t)> then);
    void prepare_processor(std::uint32_t rate);
    void processor_ready(std::uint32_t latency);
    void begin_change(std::shared_ptr<Processor> processor, const Waiter &waiter);
    void next_ready(std::uint32_t latency);
    void await_change(std::uint64_t number, std::uint64_t since);
    void install_next();
    void update_reported();
    void finish_waiters(bool ready_or_not = false);

    // Control queue: the rest
    void tick();
    void on_broker_event(bool gone);
    vspk_result attach();
    void attach_again();
    void wait_for_place();
    void check_rate_request();
    void publish_config();
    void notify();
    void read_report();
    void update_clock();
    void update_report();
    void publish_status();
    void set_state(vspk_state state);
    void report_error(const std::string &message);
    void emit(vspk_event_type type, const std::string &message);
    vspk_status current_status() const;
    std::uint32_t step_latency(vspk_buffer step) const;
    // Runs `work` on the audio queue and then `then` on the control queue.
    void ask_audio(std::function<void()> work, std::function<void()> then);
    // Runs it on the control queue after a while, unless this object has gone.
    void later(double seconds, std::function<void()> work);

    // Events queue
    void hand_over_audio();
    bool on_events_queue() const { return dispatch_get_specific(this) != nullptr; }

    const Options options_;
    const std::unique_ptr<AudioSystem> audio_;  // audio queue
    const std::unique_ptr<PowerSystem> power_;
    const std::unique_ptr<AppSystem> apps_;
    const std::unique_ptr<OffsetStore> offsets_;
    const dispatch_queue_t control_;
    const dispatch_queue_t audio_queue_;
    const dispatch_queue_t events_;
    const dispatch_queue_t prepare_queue_;

    BrokerLink link_;
    dispatch_source_t timer_ = nullptr;  // while running
    bool running_ = false;
    bool closing_ = false;  // being destroyed
    std::uint64_t ticked_at_ = 0;
    std::uint64_t started_at_ = 0;
    int waited_seconds_ = 0;  // for another router to go away
    double ran_seconds_ = 0;  // how long, once it has stopped
    std::string output_uid_;

    Waiter starting_;
    vspk_result start_result_ = VSPK_OK;
    std::vector<Waiter> stopping_;
    std::mutex set_output_lock_;  // one caller at a time, not used on the control queue
    Waiter switching_;            // to another output
    std::string old_uid_;         // where a failed switch goes back to

    // Whether the output is to run (SPEC 5.6)
    vspk_mode mode_;
    double hold_seconds_;
    std::vector<std::string> listed_apps_;
    std::vector<std::string> running_apps_;
    bool in_use_ = false;        // the virtual device, at the last look
    bool check_running_ = false;  // of in_use_
    bool check_again_ = false;
    bool demand_ = false;        // demanded() at the last look
    bool wanted_ = false;        // the same, or the hold time after it is not over
    std::uint64_t demand_ended_at_ = 0;  // host time
    std::uint64_t holds_ = 0;    // tells the hold times apart
    bool watching_apps_ = false;
    std::uint64_t app_watches_ = 0;
    bool apps_pending_ = false;  // the first list has not come yet
    std::uint64_t apps_asked_at_ = 0;

    // The phase kClosed because the output is not wanted. What is known of it is kept up to date.
    bool idle_ = false;
    bool known_ = false;         // device_ and timing_ are those of output_uid_
    std::optional<OutputTiming> idle_timing_;  // at the last look, if there has been one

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

    // The processor. An unused one is prepared anew before it is used again, if possible while the
    // output is off, so that the next sound need not wait for it.
    std::shared_ptr<Processor> processor_;  // never null
    std::uint32_t prepared_for_ = 0;        // a rate: prepared for it, or being prepared; 0 = neither
    bool processor_used_ = false;           // since then
    bool ready_ = false;                    // prepared
    std::uint64_t preparations_ = 0;        // tells them apart
    std::uint32_t processor_latency_ = 0;   // of the last one that was ready
    bool finish_when_ready_ = false;        // starting_ and switching_ wait for it only

    // The one that is to replace it while an output is open.
    std::mutex set_processor_lock_;  // one caller at a time, not used on the control queue
    std::shared_ptr<Processor> next_processor_;
    Waiter changing_;
    std::uint64_t changes_ = 0;    // tells them apart
    std::uint32_t next_rate_ = 0;  // that it has been prepared for, 0 = not yet
    std::uint32_t next_latency_ = 0;
    bool next_used_ = false;       // the renderer has it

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
    bool built_ = false;  // since start() or since it was idle
    std::string last_error_;
    RenderReport report_;
    bool report_is_new_ = true;  // else it could not be read last time
    std::uint64_t seen_callbacks_ = 0;
    bool config_due_ = false;  // to be published when the output plays
    std::uint64_t seen_callbacks_at_ = 0;  // host time
    // What the open output had played at the last looks once a second.
    struct Pace {
        std::uint64_t host, frames;
    };
    std::deque<Pace> pace_;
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
