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
constexpr double kPaceSeconds = 2.5;      // over which an output must play at half its rate at least
constexpr double kSilentSeconds = 0.5;       // without callbacks: not running, for the state
constexpr double kFirstCallbackSeconds = 2;  // USB outputs take 0.1 s (F-24)
constexpr double kNoAnswerSeconds = 5;       // from the audio system, until that is reported
constexpr double kSleepSeconds = 5;          // for closing the output before the Mac sleeps anyway
constexpr double kRecordingSeconds = 4;
constexpr double kRateChangeSeconds = 3;     // after which a rate that was asked for has come or never will
constexpr double kTailSeconds = 0.1;         // more than the latency that a sound needs to end
constexpr double kSoonSeconds = 0.3;         // after which the place of another router may be free
constexpr int kPlaceSeconds = 3;             // from then on; each time the broker checks this program
constexpr std::uint32_t kMaxFrames = 4096;   // that a processor gets at once
constexpr double kSteadySeconds = 3;         // with the timing it was built for: an output has settled

constexpr const char *kRateChanged = "the output's rate has changed";
constexpr const char *kProcessorChanged = "another processor was chosen";
constexpr const char *kTimingChanged = "the output's timing has changed";

static_assert(static_cast<int>(VSPK_STATE_STOPPED) == VSPK_OUTPUT_STOPPED);
static_assert(static_cast<int>(VSPK_STATE_STARTING) == VSPK_OUTPUT_STARTING);
static_assert(static_cast<int>(VSPK_STATE_RUNNING) == VSPK_OUTPUT_RUNNING);
static_assert(static_cast<int>(VSPK_STATE_MISSING) == VSPK_OUTPUT_MISSING);
static_assert(static_cast<int>(VSPK_STATE_IDLE) == VSPK_OUTPUT_IDLE);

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
    case VSPK_STATE_IDLE: return "idle";
    case VSPK_STATE_BUSY: return "busy";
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
               std::unique_ptr<PowerSystem> power, std::unique_ptr<AppSystem> apps,
               std::unique_ptr<OffsetStore> offsets)
    : options_(std::move(options)), audio_(std::move(audio)), power_(std::move(power)),
      apps_(std::move(apps)), offsets_(std::move(offsets)),
      control_(new_queue("io.github.jederneim.vspk.control")),
      audio_queue_(new_queue("io.github.jederneim.vspk.audio")),
      events_(new_queue("io.github.jederneim.vspk.events")),
      prepare_queue_(new_queue("io.github.jederneim.vspk.prepare")),
      link_(options_.service, control_, [this](bool gone) { on_broker_event(gone); }),
      output_uid_(options_.output_uid), mode_(options_.mode), hold_seconds_(options_.hold_seconds),
      listed_apps_(options_.apps),
      processor_(std::make_shared<Downmix>(options_.gain)),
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
    apps_->watch(nullptr);
    dispatch_sync(audio_queue_, ^{
      audio_->watch(nullptr);
    });
    dispatch_sync(prepare_queue_, ^{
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
    dispatch_release(prepare_queue_);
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

void Router::set_processor(std::unique_ptr<Processor> processor) {
    const std::lock_guard guard(set_processor_lock_);
    std::shared_ptr<Processor> next = std::move(processor);
    if (!next) next = std::make_shared<Downmix>(options_.gain);
    auto *const given = &next;
    const Waiter waiter = std::make_shared<Completion>();
    dispatch_sync(control_, ^{
      begin_change(std::move(*given), waiter);
    });
    (void)waiter->wait();
}

vspk_status Router::status() {
    __block vspk_status status;
    dispatch_sync(control_, ^{
      read_report();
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
    idle_ = known_ = false;
    started_at_ = host_now();

    // A device that does not exist is no reason to bother the broker. The phase keeps everybody else
    // from opening it meanwhile.
    phase_ = Phase::kOpening;
    const auto found = std::make_shared<DeviceResult>();
    const auto used = std::make_shared<bool>();
    ask_audio(
        [this, found, used, uid = output_uid_] {
            audio_->watch([this] {
                dispatch_async(control_, ^{
                  on_audio_changed();
                });
            });
            OutputDevice device;
            *found = audio_->find(uid, &device);
            *used = audio_->in_use();
        },
        [this, found, used] {
            phase_ = Phase::kClosed;
            in_use_ = *used;
            if (!running_) step();
            else if (*found == DeviceResult::kOk ||
                     (options_.wait && *found == DeviceResult::kNotFound))
                attach_and_open();
            else
                fail_start(*found == DeviceResult::kNotFound ? VSPK_ERROR_DEVICE_NOT_FOUND
                                                             : VSPK_ERROR_DEVICE_REFUSED);
        });
}

void Router::attach_and_open() {
    const vspk_result result = attach();
    const bool busy = options_.wait && result == VSPK_ERROR_BUSY;
    if (result != VSPK_OK && !busy) {
        fail_start(result);
        return;
    }
    blocked_ = false;
    ticked_at_ = 0;
    timer_ = new_timer(control_, NSEC_PER_SEC, ^{
      tick();
    });
    watch_apps();
    begin_demand();
    if (busy) {
        wait_for_place();
        std::exchange(starting_, nullptr)->finish(VSPK_OK);
        return;
    }
    step();
}

void Router::fail_start(vspk_result result) {
    start_result_ = result;
    stop_now();
}

void Router::stop_now() {
    if (starting_ && start_result_ == VSPK_OK) start_result_ = VSPK_ERROR_STATE;
    running_ = false;
    ran_seconds_ = host_seconds(started_at_, host_now());
    if (timer_) end_timer(timer_);
    watch_apps();
    step();
}

// The output has gone.
void Router::finish_stop() {
    set_state(VSPK_STATE_STOPPED);
    publish_status();
    renderer_.configure({});
    memory_.reset();
    link_.detach();
    finish_when_ready_ = false;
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
            asked_rate_ = 0;  // of the old one
            known_ = false;
            if (idle_ && link_.shared()) {
                switching_ = waiter;
                look();
                return;
            }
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
    if (options_.wait && result == VSPK_ERROR_BUSY) {
        wait_for_place();
        return;
    }
    if (result != VSPK_OK) {
        report_error(std::string("cannot attach again: ") + vspk_result_string(result));
        step();  // stops the output
        return;
    }
    last_error_.clear();
    if (state_ == VSPK_STATE_BUSY) set_state(VSPK_STATE_STARTING);
    // Otherwise the new output's states say it.
    if (idle_ || state_ == VSPK_STATE_MISSING) {
        publish_status();
        emit(VSPK_ROUTER_EVENT_STATE, state_name(state_));
    }
    idle_ = false;  // publishes the configuration again
    if (phase_ == Phase::kClosed) {
        restart_reason_ = "attached to the broker again";
        blocked_ = false;
        step();
    } else {
        renew("attached to the broker again");
    }
}

// Another router has the place. Soon once more, in case it is just leaving; then tick() goes on.
void Router::wait_for_place() {
    if (state_ != VSPK_STATE_BUSY)
        later(kSoonSeconds, [this] {
            if (running_ && !link_.shared()) attach_again();
        });
    set_state(VSPK_STATE_BUSY);
    step();  // stops the output
}

// Passes a client's request on to the output (SPEC 5.4). If the output takes it, look() sees the new
// rate; if not, nothing changes.
void Router::check_rate_request() {
    const vspk_shared *const shared = link_.shared();
    if (!shared || vspk_load_u64(&shared->broker.driver) == 0) return;
    const std::uint64_t request = vspk_load_u64(&shared->driver.rate_request);
    if (request == seen_request_) return;
    // Without an output the request is dropped: applied later, it would come as a surprise.
    const bool usable =
        (phase_ != Phase::kClosed || idle_) && !asleep_ && state_ != VSPK_STATE_MISSING;
    // While the output is being replaced, device_ is out of date: started(), looked_idle() and tick()
    // come back.
    if (usable && !(idle_ && known_) && (phase_ != Phase::kOpen || !renew_.empty())) return;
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

// Without the processor the latency is not known: processor_ready() comes back.
void Router::publish_config() {
    if (!ready_) {
        config_due_ = true;
        return;
    }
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
    vspk_store_u32(&block->mode, static_cast<std::uint32_t>(mode_));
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

// ---- The processor (SPEC 5.5)

// `then` gets the latency, on the control queue.
void Router::prepare(const std::shared_ptr<Processor> &processor, std::uint32_t rate,
                     std::function<void(std::uint32_t)> then) {
    if (!processor->slow_to_prepare()) {
        processor->prepare(rate, kMaxFrames);
        then(processor->latency_frames());
        return;
    }
    const std::shared_ptr<Processor> held = processor;
    dispatch_async(prepare_queue_, ^{
      held->prepare(rate, kMaxFrames);
      const std::uint32_t latency = held->latency_frames();
      dispatch_async(control_, ^{
        then(latency);
      });
    });
}

// So that it can be used at this rate and has forgotten what it played. No callback uses it.
void Router::prepare_processor(std::uint32_t rate) {
    if (prepared_for_ == rate && !processor_used_) return;
    prepared_for_ = rate;
    processor_used_ = false;
    ready_ = false;
    prepare(processor_, rate, [this, number = ++preparations_](std::uint32_t latency) {
        if (number == preparations_) processor_ready(latency);
    });
}

void Router::processor_ready(std::uint32_t latency) {
    ready_ = true;
    processor_latency_ = latency;
    update_reported();
    // It has played silence so far.
    if (phase_ == Phase::kStarting || phase_ == Phase::kOpen)
        renderer_.change_processor(processor_.get());
    if (config_due_ && link_.shared() && (idle_ || state_ == VSPK_STATE_RUNNING)) publish_config();
    if (finish_when_ready_) finish_waiters();
}

void Router::update_reported() { reported_ = target_ + processor_latency_ + timing_.latency; }

// start() and set_output() also wait for the processor, but not for ever.
void Router::finish_waiters(bool ready_or_not) {
    if (!ready_ && !ready_or_not) {
        if (finish_when_ready_) return;  // another look at the output
        finish_when_ready_ = true;
        later(kFirstCallbackSeconds, [this] {
            if (finish_when_ready_) finish_waiters(true);
        });
        return;
    }
    finish_when_ready_ = false;
    if (starting_) std::exchange(starting_, nullptr)->finish(VSPK_OK);
    if (switching_) std::exchange(switching_, nullptr)->finish(VSPK_OK);
}

void Router::begin_change(std::shared_ptr<Processor> processor, const Waiter &waiter) {
    next_processor_ = std::move(processor);
    next_rate_ = 0;
    next_used_ = false;
    changing_ = waiter;
    changes_++;
    if (phase_ == Phase::kClosed || phase_ == Phase::kOpening) {
        install_next();
    } else if (phase_ != Phase::kClosing && renew_.empty()) {
        prepare(next_processor_, device_.rate,
                [this, number = changes_](std::uint32_t latency) {
                    if (number == changes_ && next_processor_) next_ready(latency);
                });
    }  // else closed() installs it
}

// The same output is still open, or closed() would have installed it.
void Router::next_ready(std::uint32_t latency) {
    next_rate_ = device_.rate;
    next_latency_ = latency;
    if (phase_ == Phase::kClosing || !renew_.empty()) return;
    if (!ready_ || latency != processor_latency_) {
        renew(kProcessorChanged);
        return;
    }
    next_used_ = true;
    renderer_.change_processor(next_processor_.get());
    await_change(changes_, host_now());
}

void Router::await_change(std::uint64_t number, std::uint64_t since) {
    if (number != changes_ || !next_processor_) return;
    if (renderer_.processor() == next_processor_.get()) {
        install_next();
    } else if (host_seconds(since, host_now()) < kFirstCallbackSeconds) {
        later(0.005, [this, number, since] { await_change(number, since); });
    } else if (phase_ != Phase::kClosing && renew_.empty()) {
        renew(kProcessorChanged);  // there are no callbacks
    }
}

// No callback uses the old one any more.
void Router::install_next() {
    processor_ = std::move(next_processor_);
    next_processor_.reset();
    preparations_++;
    prepared_for_ = next_rate_;
    processor_used_ = next_used_;
    ready_ = next_rate_ != 0;
    if (ready_) processor_latency_ = next_latency_;
    if (idle_ && known_) {
        prepare_processor(device_.rate);
        update_reported();
        publish_config();
    }
    // A preparation of the old one may still run.
    const Waiter waiter = std::exchange(changing_, nullptr);
    dispatch_async(prepare_queue_, ^{
      waiter->finish(VSPK_OK);
    });
}

// ---- Output

bool Router::may_play() const { return running_ && wanted_ && !asleep_ && link_.shared(); }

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
    if (!running_ || asleep_ || !link_.shared()) idle_ = false;
    if (!running_) finish_stop();
    else if (asleep_) set_state(VSPK_STATE_STOPPED);
    allow_sleep();
    if (!may_play()) {
        if (running_ && !wanted_ && !asleep_ && link_.shared() && !apps_pending_) enter_idle();
    } else if (!blocked_ && power_->audio_available()) {
        open();
    }
}

void Router::renew(const std::string &reason) {
    if (renew_.empty()) renew_ = reason;
    if (state_ == VSPK_STATE_RUNNING) set_state(VSPK_STATE_STARTING);
    blocked_ = false;
    step();
}

void Router::open() {
    phase_ = Phase::kOpening;
    idle_ = false;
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
    // Outputs change their latency along with the rate, and may tell about that first (F-81).
    if (built_ && result.device.rate != device_.rate && restart_reason_ == kTimingChanged)
        restart_reason_ = kRateChanged;
    if (!adopt(result.device, result.timing)) {
        close_error_ = VSPK_ERROR_DEVICE_REFUSED;
        close();
        return;
    }
    processor_used_ = true;
    if (!result.sleep_allowed) report_error("the audio system does not let the Mac sleep");
    opened_at_ = host_now();
    timing_differs_ = false;
    if (bad_timing_ && bad_timing_->timing == timing_) bad_timing_.reset();  // not in vain
    if (options_.on_audio) {
        const auto queue = std::make_shared<AudioQueue>(
            device_.rate, static_cast<std::size_t>(device_.rate * kRecordingSeconds));
        recording_ = queue;
        dispatch_async(events_, ^{
          hand_over_audio();
          handing_over_ = queue;
        });
    }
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

// Takes over what the output is now and prepares everything for it. No output runs. False if it
// cannot be used.
bool Router::adopt(const OutputDevice &device, const OutputTiming &timing) {
    const auto target =
        latency_target(timing.buffer_frames, timing.safety_offset, options_.margin_frames);
    if (!target) return false;
    device_ = device;
    timing_ = timing;
    known_ = true;
    if (asked_rate_ == device_.rate) asked_rate_ = 0;
    target_ = *target;
    memory_ = link_.memory();
    prepare_processor(device_.rate);
    renderer_.configure({memory_->get(), host_ticks_per_second(), device_.rate, target_, kMaxFrames,
                         ready_ ? processor_.get() : nullptr});
    read_report();  // without what was measured against the old target
    update_reported();
    clock_.configure(device_.uid, device_.rate, target_);
    update_clock();  // the virtual device can start with the right clock
    return true;
}

void Router::started(bool ok) {
    phase_ = Phase::kOpen;
    if (!ok) {
        close_error_ = VSPK_ERROR_OUTPUT;
        close();
        return;
    }
    // The start may have taken long (F-24).
    seen_callbacks_at_ = opened_at_ = host_now();
    pace_.clear();
    step();
    if (phase_ != Phase::kOpen) return;
    await_callback(opens_);
    look();  // something may have changed since open()
    check_rate_request();
}

// Looks more often than once a second until the output plays.
void Router::await_callback(std::uint64_t number) {
    if (number != opens_ || phase_ != Phase::kOpen) return;
    read_report();
    if (report_.callbacks != seen_callbacks_) {
        update_report();
    } else if (host_seconds(seen_callbacks_at_, host_now()) < kFirstCallbackSeconds) {
        later(0.002, [this, number] { await_callback(number); });
        return;
    }
    finish_waiters();
}

void Router::close() {
    phase_ = Phase::kClosing;
    if (!wanted_) {
        // The next one is not built because of a fault, even if it is wanted before this one is gone.
        built_ = false;
        renew_.clear();
        restart_reason_.clear();
    }
    ask_audio([this] { output_.reset(); }, [this] { closed(); });
}

// There is no callback any more.
void Router::closed() {
    phase_ = Phase::kClosed;
    if (next_processor_) install_next();
    read_report();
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
    // It was not wanted, but may be again by now: a normal start follows.
    if (!built_ && running_ && !asleep_ && state_ == VSPK_STATE_RUNNING)
        set_state(VSPK_STATE_IDLE);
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
    known_ = false;
    if (starting_ && !(options_.wait && result == VSPK_ERROR_DEVICE_NOT_FOUND)) {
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
        if (starting_) std::exchange(starting_, nullptr)->finish(VSPK_OK);
    } else {
        set_state(VSPK_STATE_STARTING);
        report_error((restart_reason_.empty() ? "" : restart_reason_ + ", but: ") +
                     vspk_result_string(result));
        if (restart_reason_.empty()) restart_reason_ = "the output did not start at first";
    }
    // Something may have changed during the attempt.
    blocked_ = !std::exchange(look_again_, false);
    step();
}

// Compares the output with the audio system, at every notification and once a second.
void Router::look() {
    const bool idle = phase_ == Phase::kClosed && idle_;
    if (look_running_ || (phase_ != Phase::kOpen && !idle)) {
        look_again_ = true;
        return;
    }
    look_running_ = true;
    look_again_ = false;
    if (idle) {
        look_idle();
        return;
    }
    const auto found = std::make_shared<bool>();
    const auto now = std::make_shared<OutputLook>();
    ask_audio([this, found, now, uid = output_uid_] { *found = audio_->look(uid, now.get()); },
              [this, found, now, number = opens_] {
                  look_running_ = false;
                  if (phase_ == Phase::kOpen && number == opens_) looked(*found, *now);
                  if (look_again_ && (phase_ == Phase::kOpen || idle_)) look();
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
    check_use();
    if (idle_) return;  // it looks after that, so that a sound need not wait for it
    if (phase_ == Phase::kClosed) {
        blocked_ = false;
        step();
    } else {
        look();
    }
}

// ---- Whether the output is wanted (SPEC 5.6)

bool Router::demanded() const {
    if (mode_ == VSPK_MODE_ALWAYS || in_use_) return true;
    if (mode_ != VSPK_MODE_APPS) return false;
    if (apps_pending_) return demand_;  // as before, until it is known
    return std::any_of(listed_apps_.begin(), listed_apps_.end(), [this](const std::string &app) {
        return std::find(running_apps_.begin(), running_apps_.end(), app) != running_apps_.end();
    });
}

// Without a hold time, as nothing has ended.
void Router::begin_demand() {
    demand_ = false;
    demand_ = wanted_ = demanded();
    holds_++;
}

// Called after every change of what demanded() goes by.
void Router::update_demand() {
    if (!running_) return;
    const bool demand = demanded();
    if (demand == demand_) return;
    demand_ = demand;
    if (!demand) {
        demand_ended_at_ = host_now();
        if (asleep_) wanted_ = false;
        else if (wanted_) end_hold_after(hold_seconds_);
        return;
    }
    holds_++;
    if (std::exchange(wanted_, true)) return;
    blocked_ = false;
    step();
}

// Counted from the end of the demand.
void Router::end_hold_after(double seconds) {
    // What has been written is still to be played.
    if (device_.rate > 0)
        seconds = std::max(seconds, static_cast<double>(reported_) / device_.rate + kTailSeconds);
    later(std::max(seconds - host_seconds(demand_ended_at_, host_now()), 0.0),
          [this, number = ++holds_] {
              if (number != holds_ || !running_) return;
              wanted_ = false;
              step();
          });
}

void Router::set_mode(vspk_mode mode, std::vector<std::string> apps) {
    auto *const listed = &apps;
    dispatch_sync(control_, ^{
      mode_ = mode;
      listed_apps_ = std::move(*listed);
      watch_apps();
      update_demand();
      if (running_) publish_status();
    });
}

void Router::set_hold(double seconds) {
    dispatch_sync(control_, ^{
      hold_seconds_ = seconds;
      if (running_ && wanted_ && !demand_) end_hold_after(seconds);
    });
}

void Router::watch_apps() {
    const bool wanted = running_ && mode_ == VSPK_MODE_APPS;
    if (wanted == watching_apps_) return;
    watching_apps_ = wanted;
    running_apps_.clear();
    apps_pending_ = wanted;
    apps_asked_at_ = host_now();
    if (!wanted) {
        apps_->watch(nullptr);
        return;
    }
    apps_->watch([this, number = ++app_watches_](std::vector<std::string> running) {
        const auto list = std::make_shared<std::vector<std::string>>(std::move(running));
        dispatch_async(control_, ^{
          if (!watching_apps_ || number != app_watches_) return;
          running_apps_ = std::move(*list);
          apps_known();
        });
    });
}

void Router::apps_known() {
    const bool first = std::exchange(apps_pending_, false);
    update_demand();
    if (first) step();
}

// Whether anybody uses the virtual device, at every notification and once a second.
void Router::check_use() {
    if (check_running_) {
        check_again_ = true;
        return;
    }
    check_running_ = true;
    check_again_ = false;
    const auto used = std::make_shared<bool>();
    ask_audio([this, used] { *used = audio_->in_use(); },
              [this, used] {
                  check_running_ = false;
                  if (!running_) return;
                  in_use_ = *used;
                  update_demand();
                  if (check_again_) check_use();
                  if (idle_) look();
              });
}

// ---- Idle: the output is off, but its rate and latency are published as if it ran

void Router::enter_idle() {
    if (idle_) return;
    idle_ = true;
    idle_timing_.reset();
    built_ = false;
    renew_.clear();
    restart_reason_.clear();
    if (known_) prepare_processor(device_.rate);
    if (known_ && state_ != VSPK_STATE_MISSING) {
        publish_config();
        set_state(VSPK_STATE_IDLE);
    }
    look();
}

void Router::look_idle() {
    const auto result = std::make_shared<IdleLook>();
    result->uid = output_uid_;
    ask_audio(
        [this, result, known = known_, id = device_.id, rate = device_.rate,
         epoch = device_.epoch] {
            result->found = audio_->look(result->uid, &result->now);
            const OutputLook &now = result->now;
            result->changed =
                result->found && (!known || now.id != id || now.rate != rate || now.epoch != epoch);
            if (result->changed) result->result = audio_->find(result->uid, &result->device);
        },
        [this, result] {
            look_running_ = false;
            if (idle_ && link_.shared()) {
                if (result->uid == output_uid_) looked_idle(*result);
                else look_again_ = true;
            }
            if (look_again_ && (phase_ == Phase::kOpen || idle_)) look();
        });
}

void Router::looked_idle(const IdleLook &look) {
    const OutputTiming &timing = look.now.timing;
    if (!look.found || (look.changed && look.result == DeviceResult::kNotFound)) {
        finish_idle_change(VSPK_ERROR_DEVICE_NOT_FOUND);
        return;
    }
    if (look.changed) {
        if (look.result != DeviceResult::kOk || look.device.rate == 0 ||
            !adopt(look.device, timing)) {
            finish_idle_change(VSPK_ERROR_DEVICE_REFUSED);
            return;
        }
    } else if (idle_timing_ && *idle_timing_ != timing) {
        // An output may show another timing while it is open. So only a change since the last look
        // counts, not a difference from what it was open with.
        if (!adopt(device_, timing)) {
            finish_idle_change(VSPK_ERROR_DEVICE_REFUSED);
            return;
        }
    }
    idle_timing_ = timing;
    publish_config();
    set_state(VSPK_STATE_IDLE);
    finish_idle_change(VSPK_OK);
    check_rate_request();
}

// Somebody may wait for the first look at an output.
void Router::finish_idle_change(vspk_result result) {
    if (result == VSPK_OK) {
        last_error_.clear();
        if (starting_ || switching_) finish_waiters();
    } else if (starting_ && !(options_.wait && result == VSPK_ERROR_DEVICE_NOT_FOUND)) {
        fail_start(result);
    } else if (switching_) {
        output_uid_ = old_uid_;
        known_ = device_.uid == output_uid_;
        std::exchange(switching_, nullptr)->finish(result);
        look();
    } else if (result == VSPK_ERROR_DEVICE_NOT_FOUND) {
        known_ = false;
        set_state(VSPK_STATE_MISSING);
        if (starting_) std::exchange(starting_, nullptr)->finish(VSPK_OK);
    } else {
        set_state(VSPK_STATE_IDLE);  // nothing is starting
        report_error(vspk_result_string(result));
    }
}

// ---- Sleep (SPEC 5.6)

void Router::on_sleep(long token) {
    asleep_ = true;
    sleep_token_ = token;
    if (!demand_) {
        // Nothing to hold on to after the wake.
        wanted_ = false;
        holds_++;
    }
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
    if (state_ == VSPK_STATE_STOPPED && wanted_) set_state(VSPK_STATE_STARTING);
    check_use();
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
    if (link_.shared()) waited_seconds_ = 0;
    else if (state_ != VSPK_STATE_BUSY || ++waited_seconds_ % kPlaceSeconds == 0) attach_again();
    // Launch Services do not answer. The list may still come.
    if (apps_pending_ && host_seconds(apps_asked_at_, now) >= kFirstCallbackSeconds) apps_known();
    check_use();
    if (phase_ == Phase::kOpen) {
        update_report();
        check_stall();
        if (phase_ == Phase::kOpen) check_pace();
        if (phase_ == Phase::kOpen) look();
    } else if (phase_ == Phase::kClosed) {
        // Nothing can play now, for example in a dark wake: start() has done what it could.
        if (starting_ && host_seconds(started_at_, now) >= kFirstCallbackSeconds)
            std::exchange(starting_, nullptr)->finish(VSPK_OK);
        if (switching_ && !idle_ && (!may_play() || !power_->audio_available()))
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

// An output may go on with a few callbacks a second, for as long as it is open (F-43).
void Router::check_pace() {
    if (!power_->audio_available()) return pace_.clear();
    if (!report_is_new_) return;
    // Without any callback since the last look it is for check_stall() to judge.
    const bool plays = !pace_.empty() && report_.frames != pace_.back().frames;
    const std::uint64_t now = host_now();
    pace_.push_back({now, report_.frames});
    while (pace_.size() > 2 && host_seconds(pace_[1].host, now) >= kPaceSeconds) pace_.pop_front();
    const double seconds = host_seconds(pace_.front().host, now);
    if (!plays || seconds < kPaceSeconds) return;
    const auto played = static_cast<double>(report_.frames - pace_.front().frames);
    if (played < 0.5 * device_.rate * seconds) renew("the output had nearly stopped to play");
}

// Without success the last report still holds.
void Router::read_report() { report_is_new_ = renderer_.load_report(&report_); }

void Router::update_report() {
    read_report();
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
    // An old report would look like an output that has stopped, which ends the correction.
    if (report_is_new_) clock_status_ = clock_.update(report_, now);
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

// What is or would be reported with this step of the buffer.
std::uint32_t Router::step_latency(vspk_buffer step) const {
    if (!known_ || state_ == VSPK_STATE_MISSING) return 0;
    if (step == options_.buffer) return reported_;  // the device may have made something else of it
    const std::uint32_t frames = wanted_buffer({step, 0}, device_.rate, device_.buffers,
                                               timing_.safety_offset, options_.margin_frames);
    const auto target = latency_target(frames, timing_.safety_offset, options_.margin_frames);
    return target ? *target + processor_latency_ + timing_.latency : 0;
}

vspk_status Router::current_status() const {
    vspk_status s{};
    s.size = sizeof s;
    s.state = state_;
    s.mode = mode_;
    s.attached = link_.shared() != nullptr;
    s.playing = phase_ == Phase::kOpen && report_.playing != 0;
    s.seconds = running_ ? host_seconds(started_at_, host_now()) : ran_seconds_;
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
    s.least_ahead_frames = report_.least_ahead_frames;
    for (int i = 0; i < VSPK_BUFFER_STEPS; i++)
        s.step_latency_frames[i] = step_latency(static_cast<vspk_buffer>(VSPK_BUFFER_LOW_LATENCY + i));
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
