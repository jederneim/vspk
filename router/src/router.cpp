// SPDX-License-Identifier: BSL-1.0
#include "router.h"

#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <utility>

#include "host_clock.h"
#include "latency.h"

namespace vspk {
namespace {

constexpr double kStallSeconds = 3;       // without callbacks (SPEC 5.1)
constexpr double kFirstCallbackSeconds = 2;  // USB outputs take 0.1 s (F-24)
constexpr double kRecordingSeconds = 4;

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

Router::Router(Options options, std::unique_ptr<AudioSystem> audio,
               std::unique_ptr<OffsetStore> offsets)
    : options_(std::move(options)), audio_(std::move(audio)), offsets_(std::move(offsets)),
      control_(new_queue("io.github.jederneim.vspk.control")),
      events_(new_queue("io.github.jederneim.vspk.events")),
      link_(options_.service, control_, [this](bool gone) { on_broker_event(gone); }),
      output_uid_(options_.output_uid), downmix_(options_.gain),
      clock_(host_ticks_per_second(), offsets_.get()) {
    dispatch_queue_set_specific(events_, this, this, nullptr);
    if (options_.on_audio)
        audio_timer_ = new_timer(events_, NSEC_PER_SEC / 10, ^{
          hand_over_audio();
        });
}

Router::~Router() {
    // From here on a callback cannot start the router again.
    dispatch_sync(control_, ^{
      closing_ = true;
    });
    stop();
    // Blocks that are on their way use this object.
    dispatch_sync(control_, ^{
    });
    dispatch_sync(events_, ^{
      end_timer(audio_timer_);
    });
    dispatch_release(control_);
    dispatch_release(events_);
}

void Router::render(const OutputTime &time, float *out, std::uint32_t frames) VSPK_REALTIME {
    renderer_.render(time, out, frames);
    if (AudioQueue *const queue = recording_.get()) queue->push(out, frames);
}

// ---- Called from outside

vspk_result Router::start() {
    __block vspk_result result = VSPK_OK;
    dispatch_sync(control_, ^{
      result = start_now();
    });
    return result;
}

void Router::stop() {
    dispatch_sync(control_, ^{
      stop_now();
    });
    // What has been sent out arrives before this returns.
    if (!on_events_queue())
        dispatch_sync(events_, ^{
        });
}

vspk_result Router::set_output(const std::string &uid) {
    __block vspk_result result = VSPK_OK;
    dispatch_sync(control_, ^{
      if (uid == output_uid_) return;
      const std::string old = output_uid_;
      if (!running_) {
          output_uid_ = uid;
          return;
      }
      OutputDevice device;
      const DeviceResult found = audio_->find(uid, &device);
      if (found != DeviceResult::kOk) {
          result = found == DeviceResult::kNotFound ? VSPK_ERROR_DEVICE_NOT_FOUND
                                                    : VSPK_ERROR_DEVICE_REFUSED;
          return;
      }
      output_uid_ = uid;
      if (!link_.shared()) return;  // built when the broker is back
      close_output();
      result = build(device);
      if (result == VSPK_OK) {
          emit(VSPK_ROUTER_EVENT_RESTARTED, "another output was chosen");
      } else {
          output_uid_ = old;
          rebuild("the other output could not be used");
      }
    });
    return result;
}

vspk_result Router::set_processor(std::unique_ptr<Processor> processor) {
    __block vspk_result result = VSPK_OK;
    Processor *const wanted = processor.release();
    dispatch_sync(control_, ^{
      std::unique_ptr<Processor> owned(wanted);
      if (running_) result = VSPK_ERROR_STATE;
      else processor_ = std::move(owned);
    });
    return result;
}

vspk_status Router::status() {
    __block vspk_status status;
    dispatch_sync(control_, ^{
      if (output_) renderer_.load_report(&report_);
      status = current_status();
    });
    return status;
}

// ---- Start and stop

vspk_result Router::start_now() {
    if (running_ || closing_) return VSPK_ERROR_STATE;
    OutputDevice device;
    switch (audio_->find(output_uid_, &device)) {
    case DeviceResult::kNotFound: return VSPK_ERROR_DEVICE_NOT_FOUND;
    case DeviceResult::kRefused: return VSPK_ERROR_DEVICE_REFUSED;
    case DeviceResult::kOk: break;
    }
    last_error_.clear();
    if (const vspk_result result = attach(); result != VSPK_OK) return result;
    running_ = true;
    built_ = false;
    started_at_ = host_now();
    if (const vspk_result result = build(device); result != VSPK_OK) {
        stop_now();
        return result;
    }
    timer_ = new_timer(control_, NSEC_PER_SEC, ^{
      tick();
    });
    return VSPK_OK;
}

void Router::stop_now() {
    if (!running_) return;
    end_timer(timer_);
    close_output();
    set_state(VSPK_STATE_STOPPED);
    publish_status();
    detach();
    running_ = false;
}

// ---- Broker

vspk_result Router::attach() {
    const std::int32_t status = link_.attach();
    if (status != 0) return attach_result(status);
    // New memory, or that of an earlier router.
    vspk_record_writer_init(&config_writer_, host_now());
    published_ = vspk_config{};
    notify_pending_ = false;
    return VSPK_OK;
}

// Only while there is no output.
void Router::detach() {
    // Forgets the memory: the next one may get the same address.
    renderer_.configure({});
    link_.detach();
}

void Router::on_broker_event(bool gone) {
    // A notification tells of a client's rate request or of a driver that has come. The render
    // callback notices the latter by itself.
    if (!gone || !running_) return;
    close_output();
    detach();
    report_error("the broker has gone");
    set_state(VSPK_STATE_STARTING);
    attach_again();
}

bool Router::attach_again() {
    const vspk_result result = attach();
    if (result != VSPK_OK) {
        report_error(std::string("cannot attach again: ") + vspk_result_string(result));
        return false;
    }
    rebuild("attached to the broker again");
    return true;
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

// Builds the output, waits until it plays, and then publishes its rate (F-36). The latency is final
// at that moment, so a sound that starts later is not interrupted for it (F-52). If the output does
// not play in time, update_report() publishes as soon as it does.
vspk_result Router::build(const OutputDevice &device) {
    if (device.rate == 0) return VSPK_ERROR_DEVICE_REFUSED;  // one we have no number for
    // Each time, in case a restarted audio system has forgotten it.
    if (!audio_->allow_sleep()) report_error("the audio system does not let the Mac sleep");
    std::unique_ptr<Output> output = audio_->open(device, this);
    if (!output) return VSPK_ERROR_OUTPUT;
    const OutputTiming timing = output->timing();
    const auto target =
        latency_target(timing.buffer_frames, timing.safety_offset, options_.margin_frames);
    if (!target) return VSPK_ERROR_DEVICE_REFUSED;

    device_ = device;
    timing_ = timing;
    target_ = *target;
    renderer_.configure({link_.shared(), host_ticks_per_second(), device.rate, target_, 4096,
                         &processor()});
    renderer_.load_report(&report_);  // without what was measured against the old target
    reported_ = target_ + processor().latency_frames() + timing.latency;
    if (options_.on_audio) {
        const auto queue = std::make_shared<AudioQueue>(
            device.rate, static_cast<std::size_t>(device.rate * kRecordingSeconds));
        recording_ = queue;
        dispatch_async(events_, ^{
          hand_over_audio();
          handing_over_ = queue;
        });
    }
    clock_.configure(device.uid, device.rate, target_);
    update_clock();  // the virtual device can start with the right clock

    if (built_) restarts_++;
    built_ = true;
    output_ = std::move(output);
    seen_callbacks_ = report_.callbacks;
    seen_callbacks_at_ = host_now();
    config_due_ = true;
    set_state(VSPK_STATE_STARTING);
    if (!output_->start()) {
        close_output();
        return VSPK_ERROR_OUTPUT;
    }
    if (audio_->available() && wait_for_callbacks()) {
        publish_config();
        set_state(VSPK_STATE_RUNNING);
    }
    publish_status();
    last_error_.clear();
    return VSPK_OK;
}

bool Router::wait_for_callbacks() {
    const std::uint64_t begin = host_now();
    const std::uint64_t before = report_.callbacks;
    do {
        if (renderer_.load_report(&report_) && report_.callbacks != before) return true;
        usleep(1000);
    } while (host_seconds(begin, host_now()) < kFirstCallbackSeconds);
    return false;
}

void Router::close_output() {
    if (!output_) return;
    output_.reset();  // from here on there is no callback
    renderer_.load_report(&report_);
    if (recording_) {
        recording_lost_ += recording_->lost();
        recording_.reset();
        dispatch_async(events_, ^{
          hand_over_audio();
        });
    }
}

void Router::rebuild(const std::string &reason) {
    close_output();
    if (state_ == VSPK_STATE_RUNNING) set_state(VSPK_STATE_STARTING);
    OutputDevice device;
    vspk_result result = VSPK_ERROR_DEVICE_NOT_FOUND;
    switch (audio_->find(output_uid_, &device)) {
    case DeviceResult::kOk: result = build(device); break;
    case DeviceResult::kRefused: result = VSPK_ERROR_DEVICE_REFUSED; break;
    case DeviceResult::kNotFound: set_state(VSPK_STATE_MISSING); break;
    }
    if (result == VSPK_OK) emit(VSPK_ROUTER_EVENT_RESTARTED, reason);
    else report_error(reason + ", but: " + vspk_result_string(result));
}

// Compares the output with the audio system. Looking once a second notices every change; listeners
// that notice it at once belong to milestone M4.
void Router::check_output() {
    std::uint32_t id = 0, rate = 0;
    if (!audio_->look(output_uid_, &id, &rate)) {
        if (state_ == VSPK_STATE_MISSING) return;
        close_output();
        set_state(VSPK_STATE_MISSING);
        return;
    }
    const std::uint64_t now = host_now();
    if (!audio_->available()) {
        // Nothing can play now, so nothing is wrong (F-30).
        seen_callbacks_at_ = now;
        return;
    }
    if (!output_) {
        rebuild("the output is there again");
    } else if (id != device_.id) {
        rebuild("the output has come back");
    } else if (rate != device_.rate) {
        rebuild("the output's rate has changed");
    } else if (host_seconds(seen_callbacks_at_, now) > kStallSeconds) {
        rebuild("the output had stopped to play");
    }
}

// ---- Once a second

void Router::tick() {
    if (!running_) return;
    // After something has blocked the queue, two ticks can come at once. No callback in between
    // would look like an output that has stopped.
    const std::uint64_t now = host_now();
    if (host_seconds(ticked_at_, now) < 0.5) return;
    ticked_at_ = now;
    if (!link_.shared()) {
        attach_again();
    } else {
        update_report();
        check_output();
    }
    if (notify_pending_) notify();
    update_clock();
    publish_status();
    emit(VSPK_ROUTER_EVENT_STATUS, "");
}

void Router::update_report() {
    if (!output_) return;
    renderer_.load_report(&report_);
    if (report_.callbacks != seen_callbacks_) {
        seen_callbacks_ = report_.callbacks;
        seen_callbacks_at_ = host_now();
        if (config_due_) publish_config();
        set_state(VSPK_STATE_RUNNING);
    } else {
        set_state(VSPK_STATE_STARTING);
    }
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
    s.playing = output_ && report_.playing != 0;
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
