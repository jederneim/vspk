// SPDX-License-Identifier: BSL-1.0
#include "router.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "host_clock.h"
#include "latency.h"

namespace vspk {
namespace {

constexpr double kStallSeconds = 3;       // without callbacks (SPEC 5.1)
constexpr double kStallAfterWakeSeconds = 1.5;  // when audio has only just become available
constexpr double kSilentSeconds = 0.5;       // without callbacks: not running, for the state
constexpr double kFirstCallbackSeconds = 2;  // USB outputs take 0.1 s (F-24)
constexpr double kNoAnswerSeconds = 5;       // from the audio system, until that is reported
constexpr double kSleepSeconds = 5;          // for closing the output before the Mac sleeps anyway
constexpr double kRecordingSeconds = 4;
constexpr double kRateChangeSeconds = 3;     // after which a rate that was asked for has come or never will
constexpr double kSteadySeconds = 3;         // with the timing it was built for: an output has settled

constexpr const char *kRateChanged = "the output's rate has changed";
constexpr const char *kTimingChanged = "the output's timing has changed";

static_assert(static_cast<int>(VSPK_STATE_STOPPED) == VSPK_OUTPUT_STOPPED);
static_assert(static_cast<int>(VSPK_STATE_STARTING) == VSPK_OUTPUT_STARTING);
static_assert(static_cast<int>(VSPK_STATE_RUNNING) == VSPK_OUTPUT_RUNNING);
static_assert(static_cast<int>(VSPK_STATE_MISSING) == VSPK_OUTPUT_MISSING);

dispatch_queue_t new_queue(const char *name) {
    return dispatch_queue_create(
        name, dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL,
                                                      QOS_CLASS_USER_INITIATED, 0));
}

dispatch_source_t new_timer(dispatch_queue_t queue, std::uint64_t period, dispatch_block_t block) {
    const dispatch_source_t timer =
        dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, queue);
    dispatch_source_set_timer(timer, dispatch_time(DISPATCH_TIME_NOW, static_cast<int64_t>(period)),
                              period, period / 20);
    dispatch_source_set_event_handler(timer, block);
    dispatch_resume(timer);
    return timer;
}

void end_timer(dispatch_source_t &timer) {
    if (!timer) return;
    dispatch_source_cancel(timer);
    dispatch_release(timer);
    timer = nullptr;
}

const char *state_name(vspk_state state) {
    switch (state) {
    case VSPK_STATE_STOPPED: return "stopped";
    case VSPK_STATE_STARTING: return "starting";
    case VSPK_STATE_RUNNING: return "running";
    case VSPK_STATE_MISSING: return "missing";
    }
    return "?";
}

}  // namespace

class Router::Completion {
public:
    Completion() : done_(dispatch_semaphore_create(0)) {}
    ~Completion() { dispatch_release(done_); }
    Completion(const Completion &) = delete;
    Completion &operator=(const Completion &) = delete;
    void finish(vspk_result result) {
        result_ = result;
        dispatch_semaphore_signal(done_);
    }
    vspk_result wait() {
        dispatch_semaphore_wait(done_, DISPATCH_TIME_FOREVER);
        return result_;
    }

private:
    const dispatch_semaphore_t done_;
    vspk_result result_ = VSPK_OK;
};

Router::Router(Options options, std::unique_ptr<AudioSystem> audio,
               std::unique_ptr<PowerSystem> power, std::unique_ptr<OffsetStore> offsets)
    : options_(std::move(options)), audio_(std::move(audio)), power_(std::move(power)),
      offsets_(std::move(offsets)), control_(new_queue("io.github.jederneim.vspk.control")),
      audio_queue_(new_queue("io.github.jederneim.vspk.audio")),
      events_(new_queue("io.github.jederneim.vspk.events")),
      link_(options_.service, control_, [this](bool gone) { on_broker_event(gone); }),
      output_uid_(options_.output_uid), downmix_(options_.gain),
      clock_(host_ticks_per_second(), offsets_.get()) {
    dispatch_queue_set_specific(events_, this, this, nullptr);
    if (options_.on_audio)
        audio_timer_ = new_timer(events_, NSEC_PER_SEC / 10, ^{
          hand_over_audio();
        });
    power_->watch(
        [this](long token) {
            dispatch_async(control_, ^{
              on_sleep(token);
            });
        },
        [this] {
            dispatch_async(control_, ^{
              on_wake();
            });
        });
}

Router::~Router() {
    // From here on a callback cannot start the router again.
    dispatch_sync(control_, ^{
      closing_ = true;
    });
    stop();
    // Nothing sends a block to the control queue any more after these two.
    power_->watch(nullptr, nullptr);
    dispatch_sync(audio_queue_, ^{
      audio_->watch(nullptr);
    });
    // Blocks that are on their way use this object. The stopped router starts no new job.
    for (int i = 0; i < 2; i++) {
        dispatch_sync(control_, ^{
          alive_.reset();
        });
        dispatch_sync(audio_queue_, ^{
        });
    }
    dispatch_sync(control_, ^{
    });
    dispatch_sync(events_, ^{
      end_timer(audio_timer_);
    });
    dispatch_release(control_);
    dispatch_release(audio_queue_);
    dispatch_release(events_);
}

void Router::ask_audio(std::function<void()> work, std::function<void()> then) {
    if (jobs_++ == 0) job_since_ = host_now();
    dispatch_async(audio_queue_, ^{
      work();
      dispatch_async(control_, ^{
        jobs_--;
        job_since_ = host_now();
        no_answer_reported_ = false;
        then();
      });
    });
}

void Router::later(double seconds, std::function<void()> work) {
    const std::weak_ptr<int> alive = alive_;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, static_cast<int64_t>(seconds * NSEC_PER_SEC)),
                   control_, ^{
                     if (!alive.expired()) work();
                   });
}

void Router::render(const OutputTime &time, float *out, std::uint32_t frames) VSPK_REALTIME {
    renderer_.render(time, out, frames);
    if (AudioQueue *const queue = recording_.get()) queue->push(out, frames);
}

// ---- Called from outside

vspk_result Router::start() {
    const Waiter waiter = std::make_shared<Completion>();
    dispatch_sync(control_, ^{
      begin_start(waiter);
    });
    return waiter->wait();
}

void Router::stop() {
    const Waiter waiter = std::make_shared<Completion>();
    dispatch_sync(control_, ^{
      if (!running_ && stopping_.empty() && phase_ == Phase::kClosed) {
          waiter->finish(VSPK_OK);
          return;
      }
      stopping_.push_back(waiter);
      if (running_) stop_now();
    });
    (void)waiter->wait();
    // What has been sent out arrives before this returns.
    if (!on_events_queue())
        dispatch_sync(events_, ^{
        });
}

vspk_result Router::set_output(const std::string &uid) {
    const std::lock_guard guard(set_output_lock_);
    const Waiter waiter = std::make_shared<Completion>();
    dispatch_sync(control_, ^{
      begin_set_output(uid, waiter);
    });
    return waiter->wait();
}

vspk_result Router::set_processor(std::unique_ptr<Processor> processor) {
    __block vspk_result result = VSPK_OK;
    Processor *const wanted = processor.release();
    dispatch_sync(control_, ^{
      std::unique_ptr<Processor> owned(wanted);
      if (running_ || phase_ != Phase::kClosed) result = VSPK_ERROR_STATE;
      else processor_ = std::move(owned);
    });
    return result;
}

vspk_status Router::status() {
    __block vspk_status status;
    dispatch_sync(control_, ^{
      renderer_.load_report(&report_);
      status = current_status();
    });
    return status;
}

// ---- Start and stop

void Router::begin_start(const Waiter &waiter) {
    if (running_ || closing_ || phase_ != Phase::kClosed) {
        waiter->finish(VSPK_ERROR_STATE);
        return;
    }
    running_ = true;
    starting_ = waiter;
    start_result_ = VSPK_OK;
    built_ = false;
    renew_.clear();
    restart_reason_.clear();
    bad_timing_.reset();
    asked_rate_ = 0;
    last_error_.clear();
    was_unavailable_ = false;
    started_at_ = host_now();

    // A device that does not exist is no reason to bother the broker. The phase keeps everybody else
    // from opening it meanwhile.
    phase_ = Phase::kOpening;
    const auto found = std::make_shared<DeviceResult>();
    ask_audio(
        [this, found, uid = output_uid_] {
            audio_->watch([this] {
                dispatch_async(control_, ^{
                  on_audio_changed();
                });
            });
            OutputDevice device;
            *found = audio_->find(uid, &device);
        },
        [this, found] {
            phase_ = Phase::kClosed;
            if (!running_) step();
            else if (*found == DeviceResult::kOk) attach_and_open();
            else
                fail_start(*found == DeviceResult::kNotFound ? VSPK_ERROR_DEVICE_NOT_FOUND
                                                             : VSPK_ERROR_DEVICE_REFUSED);
        });
}

void Router::attach_and_open() {
    if (const vspk_result result = attach(); result != VSPK_OK) {
        fail_start(result);
        return;
    }
    blocked_ = false;
    ticked_at_ = 0;
    timer_ = new_timer(control_, NSEC_PER_SEC, ^{
      tick();
    });
    step();
}

void Router::fail_start(vspk_result result) {
    start_result_ = result;
    stop_now();
}

void Router::stop_now() {
    if (starting_ && start_result_ == VSPK_OK) start_result_ = VSPK_ERROR_STATE;
    running_ = false;
    if (timer_) end_timer(timer_);
    step();
}

// The output has gone.
void Router::finish_stop() {
    set_state(VSPK_STATE_STOPPED);
    publish_status();
    renderer_.configure({});
    memory_.reset();
    link_.detach();
    if (switching_) std::exchange(switching_, nullptr)->finish(VSPK_OK);
    if (starting_) std::exchange(starting_, nullptr)->finish(start_result_);
    for (const Waiter &waiter : std::exchange(stopping_, {})) waiter->finish(VSPK_OK);
}

void Router::begin_set_output(const std::string &uid, const Waiter &waiter) {
    if (uid == output_uid_ || !running_) {
        output_uid_ = uid;
        waiter->finish(VSPK_OK);
        return;
    }
    const auto found = std::make_shared<DeviceResult>();
    ask_audio(
        [this, found, uid] {
            OutputDevice device;
            *found = audio_->find(uid, &device);
        },
        [this, found, uid, waiter] {
            if (*found != DeviceResult::kOk) {
                waiter->finish(*found == DeviceResult::kNotFound ? VSPK_ERROR_DEVICE_NOT_FOUND
                                                                 : VSPK_ERROR_DEVICE_REFUSED);
                return;
            }
            old_uid_ = std::exchange(output_uid_, uid);
            if (!may_play()) {
                // Built when the router can play again.
                waiter->finish(VSPK_OK);
                return;
            }
            switching_ = waiter;
            renew("another output was chosen");
        });
}

// ---- Broker

vspk_result Router::attach() {
    const std::int32_t status = link_.attach();
    if (status != 0) return attach_result(status);
    // New memory, or that of an earlier router.
    vspk_record_writer_init(&config_writer_, host_now());
    published_ = vspk_config{};
    notify_pending_ = false;
    // What was asked for while no router was there has been settled by the driver itself.
    seen_request_ = vspk_load_u64(&link_.shared()->driver.rate_request);
    return VSPK_OK;
}

void Router::on_broker_event(bool gone) {
    if (!running_) return;
    if (!gone) {
        // A client's rate request, or a driver that has come. The render callback notices the latter
        // by itself.
        check_rate_request();
        return;
    }
    // The output goes on with the old memory until there is a new one.
    link_.detach();
    report_error("the broker has gone");
    if (state_ == VSPK_STATE_RUNNING) set_state(VSPK_STATE_STARTING);
    attach_again();
}

void Router::attach_again() {
    const vspk_result result = attach();
    if (result != VSPK_OK) {
        report_error(std::string("cannot attach again: ") + vspk_result_string(result));
        step();  // stops the output
        return;
    }
    last_error_.clear();
    if (phase_ == Phase::kClosed) {
        restart_reason_ = "attached to the broker again";
        blocked_ = false;
        step();
    } else {
        renew("attached to the broker again");
    }
}

// Passes a client's request on to the output (SPEC 5.4). If the output takes it, look() sees the new
// rate; if not, nothing changes.
void Router::check_rate_request() {
    const vspk_shared *const shared = link_.shared();
    if (!shared || vspk_load_u64(&shared->broker.driver) == 0) return;
    const std::uint64_t request = vspk_load_u64(&shared->driver.rate_request);
    if (request == seen_request_) return;
    // Without an output the request is dropped: applied later, it would come as a surprise.
    const bool usable = phase_ != Phase::kClosed && !asleep_ && state_ != VSPK_STATE_MISSING;
    // While the output is being replaced, device_ is out of date: started() and tick() come back.
    if (usable && (phase_ != Phase::kOpen || !renew_.empty())) return;
    seen_request_ = request;
    if (!usable) return;
    const std::uint32_t rate = vspk_rate_request_rate(request);
    // An output takes a while to change (F-35). The last request counts, also if it takes back one
    // that is on its way.
    const std::uint64_t now = host_now();
    const bool changing = asked_rate_ != 0 && host_seconds(asked_at_, now) < kRateChangeSeconds;
    if (rate == (changing ? asked_rate_ : device_.rate) ||
        std::find(device_.rates.begin(), device_.rates.end(), rate) == device_.rates.end())
        return;
    asked_rate_ = rate;
    asked_at_ = now;
    const auto accepted = std::make_shared<bool>();
    ask_audio([this, accepted, id = device_.id, rate] { *accepted = audio_->set_rate(id, rate); },
              [this, accepted, rate] {
                  if (*accepted) return;
                  if (asked_rate_ == rate) asked_rate_ = 0;
                  emit(VSPK_ROUTER_EVENT_ERROR,
                       "the output refuses " + std::to_string(rate) + " Hz");
              });
}

void Router::publish_config() {
    config_due_ = false;
    vspk_config config{};
    config.configured = 1;
    config.rate_count = static_cast<std::uint32_t>(device_.rates.size());
    std::copy(device_.rates.begin(), device_.rates.end(), config.rates);
    config.output_rate = device_.rate;
    config.latency_frames = reported_;
    // The same again would do no harm, but there is no need to wake the others.
    if (std::memcmp(&config, &published_, sizeof config) == 0) return;
    vspk_config_store(link_.shared(), &config_writer_, &config);
    published_ = config;
    notify();
}

void Router::notify() { notify_pending_ = !link_.notify(); }

void Router::publish_status() {
    vspk_shared *const shared = link_.shared();
    if (!shared) return;
    vspk_router_block *const block = &shared->router;
    vspk_store_u32(&block->mode, VSPK_MODE_ALWAYS);
    vspk_store_u32(&block->output_state, static_cast<std::uint32_t>(state_));
    vspk_store_u32(&block->target_latency_frames, target_);
    vspk_store_u32(&block->measured_latency_frames,
                   vspk_f32_bits(static_cast<float>(clock_status_.latency_frames.value_or(0))));
    vspk_store_u64(&block->late_frames, report_.late_frames);
    vspk_store_u64(&block->lost_frames, report_.lost_frames + report_.missed_frames);
    vspk_store_u64(&block->skipped_frames, report_.skipped_frames);
    vspk_store_u64(&block->clipped_samples, report_.clipped_samples);
    vspk_store_u64(&block->output_restarts, restarts_);
}

// ---- Output

bool Router::may_play() const { return running_ && !asleep_ && link_.shared(); }

// Leads the output towards what is wanted. Called after every change; while the audio queue is at
// work, its answer calls this again.
void Router::step() {
    switch (phase_) {
    case Phase::kOpening:
    case Phase::kStarting:
    case Phase::kClosing: return;
    case Phase::kOpen:
        if (!may_play() || !renew_.empty()) close();
        return;
    case Phase::kClosed: break;
    }
    if (!running_) finish_stop();
    else if (asleep_) set_state(VSPK_STATE_STOPPED);
    allow_sleep();
    if (may_play() && !blocked_ && power_->audio_available()) open();
}

void Router::renew(const std::string &reason) {
    if (renew_.empty()) renew_ = reason;
    if (state_ == VSPK_STATE_RUNNING) set_state(VSPK_STATE_STARTING);
    blocked_ = false;
    step();
}

void Router::open() {
    phase_ = Phase::kOpening;
    if (!renew_.empty()) restart_reason_ = std::exchange(renew_, {});
    look_again_ = false;
    const auto result = std::make_shared<Opened>();
    ask_audio(
        [this, result, uid = output_uid_] {
            // Each time, in case a restarted audio system has forgotten it.
            result->sleep_allowed = audio_->allow_sleep();
            result->found = audio_->find(uid, &result->device);
            if (result->found != DeviceResult::kOk || result->device.rate == 0) return;
            output_ = audio_->open(result->device, this);
            if (!output_) return;
            result->open = true;
            result->timing = output_->timing();
        },
        [this, result] { opened(*result); });
}

// Prepares everything for the new output before it starts, so that its first callback already has the
// right target and clock.
void Router::opened(const Opened &result) {
    if (!result.open) {
        phase_ = Phase::kClosed;
        open_failed(result.found == DeviceResult::kNotFound ? VSPK_ERROR_DEVICE_NOT_FOUND
                    : result.found == DeviceResult::kRefused || result.device.rate == 0
                        ? VSPK_ERROR_DEVICE_REFUSED
                        : VSPK_ERROR_OUTPUT);
        return;
    }
    if (!may_play() || !renew_.empty()) {
        close();
        return;
    }
    const auto target = latency_target(result.timing.buffer_frames, result.timing.safety_offset,
                                       options_.margin_frames);
    if (!target) {
        close_error_ = VSPK_ERROR_DEVICE_REFUSED;
        close();
        return;
    }
    if (!result.sleep_allowed) report_error("the audio system does not let the Mac sleep");

    // Outputs change their latency along with the rate, and may tell about that first (F-81).
    if (built_ && result.device.rate != device_.rate && restart_reason_ == kTimingChanged)
        restart_reason_ = kRateChanged;
    device_ = result.device;
    timing_ = result.timing;
    opened_at_ = host_now();
    timing_differs_ = false;
    if (asked_rate_ == device_.rate) asked_rate_ = 0;
    if (bad_timing_ && bad_timing_->timing == timing_) bad_timing_.reset();  // not in vain
    target_ = *target;
    memory_ = link_.memory();
    renderer_.configure({memory_->get(), host_ticks_per_second(), device_.rate, target_, 4096,
                         &processor()});
    renderer_.load_report(&report_);  // without what was measured against the old target
    reported_ = target_ + processor().latency_frames() + timing_.latency;
    if (options_.on_audio) {
        const auto queue = std::make_shared<AudioQueue>(
            device_.rate, static_cast<std::size_t>(device_.rate * kRecordingSeconds));
        recording_ = queue;
        dispatch_async(events_, ^{
          hand_over_audio();
          handing_over_ = queue;
        });
    }
    clock_.configure(device_.uid, device_.rate, target_);
    update_clock();  // the virtual device can start with the right clock

    if (built_) restarts_++;
    announce_ = built_;
    built_ = true;
    opens_++;
    seen_callbacks_ = report_.callbacks;
    seen_callbacks_at_ = host_now();
    // Published when the output plays (F-36). The latency is final at that moment, so a sound that
    // starts later is not interrupted for it (F-52).
    config_due_ = true;
    set_state(VSPK_STATE_STARTING);

    phase_ = Phase::kStarting;
    const auto ok = std::make_shared<bool>();
    ask_audio([this, ok] { *ok = output_->start(); }, [this, ok] { started(*ok); });
}

void Router::started(bool ok) {
    phase_ = Phase::kOpen;
    if (!ok) {
        close_error_ = VSPK_ERROR_OUTPUT;
        close();
        return;
    }
    // The start may have taken long (F-24).
    seen_callbacks_at_ = host_now();
    step();
    if (phase_ != Phase::kOpen) return;
    await_callback(opens_);
    look();  // something may have changed since open()
    check_rate_request();
}

// Looks more often than once a second until the output plays.
void Router::await_callback(std::uint64_t number) {
    if (number != opens_ || phase_ != Phase::kOpen) return;
    renderer_.load_report(&report_);
    if (report_.callbacks != seen_callbacks_) {
        update_report();
    } else if (host_seconds(seen_callbacks_at_, host_now()) < kFirstCallbackSeconds) {
        later(0.002, [this, number] { await_callback(number); });
        return;
    }
    if (starting_) std::exchange(starting_, nullptr)->finish(VSPK_OK);
    if (switching_) std::exchange(switching_, nullptr)->finish(VSPK_OK);
}

void Router::close() {
    phase_ = Phase::kClosing;
    ask_audio([this] { output_.reset(); }, [this] { closed(); });
}

// There is no callback any more.
void Router::closed() {
    phase_ = Phase::kClosed;
    renderer_.load_report(&report_);
    if (recording_) {
        recording_lost_ += recording_->lost();
        recording_.reset();
        dispatch_async(events_, ^{
          hand_over_audio();
        });
    }
    if (memory_ != link_.memory()) {
        renderer_.configure({});  // forgets the memory: the next one may get the same address
        memory_.reset();
    }
    if (close_error_) {
        const vspk_result result = *std::exchange(close_error_, std::nullopt);
        if (running_) {
            open_failed(result);
            return;
        }
    }
    step();
}

void Router::open_failed(vspk_result result) {
    if (!renew_.empty()) {
        // Something else is wanted meanwhile, perhaps another output: this attempt says nothing
        // about it.
        blocked_ = false;
        step();
        return;
    }
    if (!running_ || asleep_) {
        step();
        return;
    }
    if (starting_) {
        fail_start(result);
        return;
    }
    if (switching_) {
        output_uid_ = old_uid_;
        std::exchange(switching_, nullptr)->finish(result);
        restart_reason_ = "the other output could not be used";
        blocked_ = false;
        step();
        return;
    }
    if (result == VSPK_ERROR_DEVICE_NOT_FOUND) {
        set_state(VSPK_STATE_MISSING);
        restart_reason_ = "the output has come back";
    } else {
        set_state(VSPK_STATE_STARTING);
        report_error((restart_reason_.empty() ? "" : restart_reason_ + ", but: ") +
                     vspk_result_string(result));
    }
    // Something may have changed during the attempt.
    blocked_ = !std::exchange(look_again_, false);
    step();
}

// Compares the output with the audio system, at every notification and once a second.
void Router::look() {
    if (look_running_ || phase_ != Phase::kOpen) {
        look_again_ = true;
        return;
    }
    look_running_ = true;
    look_again_ = false;
    const auto found = std::make_shared<bool>();
    const auto now = std::make_shared<OutputLook>();
    ask_audio([this, found, now, uid = output_uid_] { *found = audio_->look(uid, now.get()); },
              [this, found, now, number = opens_] {
                  look_running_ = false;
                  if (phase_ != Phase::kOpen || number != opens_) return;
                  looked(*found, *now);
                  if (look_again_ && phase_ == Phase::kOpen) look();
              });
}

void Router::looked(bool found, const OutputLook &now) {
    if (!renew_.empty() || !may_play()) return;
    if (!found) {
        set_state(VSPK_STATE_MISSING);
        renew("the output has come back");
    } else if (now.epoch != device_.epoch) {
        renew("the audio system has restarted");
    } else if (now.id != device_.id) {
        renew("the output has come back");
    } else if (now.rate != device_.rate) {
        renew(kRateChanged);
    } else if (now.timing != timing_) {
        // Once for each value: an output may show another one whenever it is open. If it has been
        // right for a while, this is a change like any other.
        const bool settled = !timing_differs_ && host_seconds(opened_at_, host_now()) > kSteadySeconds;
        timing_differs_ = true;
        if (!settled && bad_timing_ && bad_timing_->id == now.id && bad_timing_->rate == now.rate &&
            bad_timing_->timing == now.timing)
            return;
        bad_timing_ = now;
        renew(kTimingChanged);
    } else {
        timing_differs_ = false;
    }
}

void Router::on_audio_changed() {
    if (!running_) return;
    if (phase_ == Phase::kClosed) {
        blocked_ = false;
        step();
    } else {
        look();
    }
}

// ---- Sleep (SPEC 5.6)

void Router::on_sleep(long token) {
    asleep_ = true;
    sleep_token_ = token;
    step();
    // An audio system that does not answer must not hold the Mac.
    if (sleep_token_)
        later(kSleepSeconds, [this, token] {
            if (sleep_token_ == token) allow_sleep();
        });
}

void Router::on_wake() {
    asleep_ = false;
    allow_sleep();
    if (!running_) return;
    if (state_ == VSPK_STATE_STOPPED) set_state(VSPK_STATE_STARTING);
    if (phase_ == Phase::kClosed) renew_.clear();  // what it was before no longer matters
    restart_reason_ = "the Mac has woken up";
    blocked_ = false;
    step();
}

void Router::allow_sleep() {
    if (sleep_token_) power_->allow_sleep(*std::exchange(sleep_token_, std::nullopt));
}

// ---- Once a second

void Router::tick() {
    if (!running_) return;
    // After something has blocked the queue, two ticks can come at once. No callback in between
    // would look like an output that has stopped.
    const std::uint64_t now = host_now();
    if (host_seconds(ticked_at_, now) < 0.5) return;
    ticked_at_ = now;
    if (!link_.shared()) attach_again();
    if (phase_ == Phase::kOpen) {
        update_report();
        check_stall();
        if (phase_ == Phase::kOpen) look();
    } else if (phase_ == Phase::kClosed) {
        // Nothing can play now, for example in a dark wake: start() has done what it could.
        if (starting_ && host_seconds(started_at_, now) >= kFirstCallbackSeconds)
            std::exchange(starting_, nullptr)->finish(VSPK_OK);
        if (switching_ && (!may_play() || !power_->audio_available()))
            std::exchange(switching_, nullptr)->finish(VSPK_OK);
        blocked_ = false;
        step();
    }
    if (jobs_ > 0 && host_seconds(job_since_, now) > kNoAnswerSeconds &&
        !std::exchange(no_answer_reported_, true))
        emit(VSPK_ROUTER_EVENT_ERROR, "the audio system does not answer");
    check_rate_request();
    if (notify_pending_) notify();
    update_clock();
    publish_status();
    emit(VSPK_ROUTER_EVENT_STATUS, "");
}

void Router::check_stall() {
    if (!power_->audio_available()) {
        // Nothing can play now, so nothing is wrong (F-30).
        seen_callbacks_at_ = host_now();
        was_unavailable_ = true;
        available_seen_ = false;
        return;
    }
    if (was_unavailable_ && !std::exchange(available_seen_, true)) {
        // It has come back since the last look, so the time counts from now.
        seen_callbacks_at_ = host_now();
        later(kStallAfterWakeSeconds, [this, number = opens_] {
            if (number != opens_ || phase_ != Phase::kOpen) return;
            update_report();
            check_stall();
        });
        return;
    }
    if (host_seconds(seen_callbacks_at_, host_now()) >=
        (was_unavailable_ ? kStallAfterWakeSeconds : kStallSeconds))
        renew("the output had stopped to play");
}

void Router::update_report() {
    renderer_.load_report(&report_);
    if (report_.callbacks == seen_callbacks_) {
        // The last look may have been only a moment ago.
        if (state_ != VSPK_STATE_MISSING &&
            host_seconds(seen_callbacks_at_, host_now()) > kSilentSeconds)
            set_state(VSPK_STATE_STARTING);
        return;
    }
    seen_callbacks_ = report_.callbacks;
    seen_callbacks_at_ = host_now();
    was_unavailable_ = false;
    // Not if it is about to be replaced.
    if (!renew_.empty() || !link_.shared()) return;
    if (config_due_) publish_config();
    set_state(VSPK_STATE_RUNNING);
    last_error_.clear();
    if (!announce_) return;
    announce_ = false;
    publish_status();
    emit(VSPK_ROUTER_EVENT_RESTARTED, restart_reason_);
}

void Router::update_clock() {
    if (device_.rate == 0) return;
    const std::uint64_t now = host_now();
    clock_status_ = clock_.update(report_, now);
    renderer_.set_output_rate(clock_status_.output_ticks_per_frame);
    if (vspk_shared *const shared = link_.shared())
        vspk_clock_request_store(shared, clock_status_.ticks_per_frame, now);

    if (report_.placement == seen_placement_) return;
    const bool new_sound = report_.start != seen_start_;
    seen_placement_ = report_.placement;
    seen_start_ = report_.start;
    if (new_sound) {
        emit(VSPK_ROUTER_EVENT_SOUND_STARTED,
             "a sound has started, " + std::to_string(report_.spare_frames) + " frames to spare");
    } else {
        emit(VSPK_ROUTER_EVENT_SOUND_REPLACED, "the sound was placed again");
    }
}

// ---- Status and events

vspk_status Router::current_status() const {
    vspk_status s{};
    s.size = sizeof s;
    s.state = state_;
    s.mode = VSPK_MODE_ALWAYS;
    s.attached = link_.shared() != nullptr;
    s.playing = phase_ == Phase::kOpen && report_.playing != 0;
    s.seconds = running_ ? host_seconds(started_at_, host_now()) : 0;
    s.sample_rate = device_.rate;
    s.buffer_frames = timing_.buffer_frames;
    s.target_latency_frames = target_;
    s.reported_latency_frames = reported_;
    s.latency_frames = clock_status_.latency_frames.value_or(std::nan(""));
    s.offset_ppm = clock_status_.offset_ppm;
    s.correction_ppm = clock_status_.correction_ppm;
    s.offset_source = clock_status_.source == OffsetSource::kMeasured ? VSPK_OFFSET_MEASURED
                      : clock_status_.source == OffsetSource::kSaved  ? VSPK_OFFSET_SAVED
                                                                      : VSPK_OFFSET_NONE;
    s.callbacks = report_.callbacks;
    s.start_number = report_.start;
    s.placements = report_.placement;
    s.spare_frames = report_.spare_frames;
    s.late_frames = report_.late_frames;
    s.lost_frames = report_.lost_frames;
    s.missed_frames = report_.missed_frames;
    s.skipped_frames = report_.skipped_frames;
    s.clipped_samples = report_.clipped_samples;
    s.output_restarts = restarts_;
    s.recording_lost_frames = recording_lost_ + (recording_ ? recording_->lost() : 0);
    return s;
}

void Router::set_state(vspk_state state) {
    if (state == state_) return;
    state_ = state;
    publish_status();
    emit(VSPK_ROUTER_EVENT_STATE, state_name(state));
}

// Once, however often it is tried again.
void Router::report_error(const std::string &message) {
    if (message == last_error_) return;
    last_error_ = message;
    emit(VSPK_ROUTER_EVENT_ERROR, message);
}

void Router::emit(vspk_event_type type, const std::string &message) {
    if (!options_.on_event) return;
    const vspk_status status = current_status();
    const std::string text = message;  // a block would capture the reference
    dispatch_async(events_, ^{
      options_.on_event(type, text, status);
    });
}

void Router::hand_over_audio() {
    const std::shared_ptr<AudioQueue> queue = handing_over_;
    if (!queue) return;
    queue->drain([&](const float *stereo, std::size_t frames) {
        options_.on_audio(stereo, frames, queue->sample_rate());
    });
}

}  // namespace vspk
