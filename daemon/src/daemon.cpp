// SPDX-License-Identifier: BSL-1.0
#include "daemon.h"

#include <os/log.h>
#include <time.h>
#include <unistd.h>

#include <memory>
#include <tuple>
#include <utility>

#include "plist_file.h"

namespace vspk {
namespace {

constexpr double kRetrySeconds = 3;
// How long an error of the router is still shown after all is well again.
constexpr double kErrorSeconds = 30;
// A router that has just gone may still have its place at the broker.
constexpr int kPlaceTries = 20;
constexpr useconds_t kPlacePause = 100000;

double wall_time() {
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    return static_cast<double>(now.tv_sec) + static_cast<double>(now.tv_nsec) * 1e-9;
}

const char *state_text(vspk_state state) {
    switch (state) {
    case VSPK_STATE_STOPPED: return "stopped";
    case VSPK_STATE_STARTING: return "starting";
    case VSPK_STATE_RUNNING: return "running";
    case VSPK_STATE_MISSING: return "waiting for the output";
    case VSPK_STATE_IDLE: return "idle";
    case VSPK_STATE_BUSY: return "waiting for another router to go away";
    }
    return "in an unknown state";
}

bool needs_new_router(const Settings &from, const Settings &to) {
    return from.buffer != to.buffer || from.margin != to.margin;
}
bool same_rendering(const Settings &a, const Settings &b) {
    return a.rendering == b.rendering && a.hrtf == b.hrtf && a.room == b.room;
}

// Whether the failure is about the output that was asked for, and not about the rest of the system.
bool about_output(vspk_result result) {
    return result == VSPK_ERROR_ARGUMENT || result == VSPK_ERROR_DEVICE_NOT_FOUND ||
           result == VSPK_ERROR_DEVICE_REFUSED || result == VSPK_ERROR_OUTPUT;
}

std::vector<const char *> pointers(const std::vector<std::string> &texts) {
    std::vector<const char *> all;
    for (const std::string &text : texts) all.push_back(text.c_str());
    return all;
}

}  // namespace

DaemonSystem real_daemon_system() {
    DaemonSystem s;
    s.create_router = vspk_router_create;
    s.unconfigure = vspk_unconfigure;
    s.list_outputs = [](std::vector<OutputInfo> *all) {
        return vspk_list_outputs(
            [](void *context, const vspk_output *o) {
                static_cast<std::vector<OutputInfo> *>(context)->push_back(
                    {o->uid, o->name, o->rate, {o->rates, o->rates + o->rate_count}, o->has_input});
            },
            all);
    };
    struct Watch {
        std::function<void()> changed;
        vspk_outputs_watch *handle = nullptr;
    };
    s.watch_outputs = [watch = std::make_shared<Watch>()](std::function<void()> changed) {
        vspk_outputs_watch_end(std::exchange(watch->handle, nullptr));
        watch->changed = std::move(changed);
        if (watch->changed)
            (void)vspk_outputs_watch_begin(
                [](void *context) { static_cast<Watch *>(context)->changed(); }, watch.get(),
                &watch->handle);
    };
    // Until the binaural processor is connected (docs/ROADMAP.md, M9) there is only the router's own
    // downmix.
    s.render = [](vspk_router *, const Settings &, std::string *) { return VSPK_RENDERING_DOWNMIX; };
    s.log = [log = os_log_create("io.github.jederneim.vspk", "daemon")](bool error,
                                                                       const std::string &message) {
        os_log_with_type(log, error ? OS_LOG_TYPE_ERROR : OS_LOG_TYPE_DEFAULT, "%{public}s",
                         message.c_str());
    };
    s.settings_path = support_file("settings.plist");
    return s;
}

Daemon::Daemon(DaemonSystem system, std::function<void(unsigned)> changed)
    : system_(std::move(system)),
      changed_(std::move(changed)),
      work_(dispatch_queue_create("vspk.daemon", DISPATCH_QUEUE_SERIAL)),
      listing_(dispatch_queue_create("vspk.daemon.outputs", DISPATCH_QUEUE_SERIAL)),
      file_(system_.settings_path) {}

Daemon::~Daemon() {
    system_.watch_outputs(nullptr);
    dispatch_sync(work_, ^{
      closing_ = true;
      alive_.reset();
      drop_router();
    });
    dispatch_sync(listing_, ^{
    });
    dispatch_release(work_);
    dispatch_release(listing_);
}

void Daemon::start() {
    // The settings can be asked for at once; the rest takes its time.
    std::string problem;
    Settings loaded = file_.load(&problem);
    {
        const std::lock_guard guard(lock_);
        settings_ = loaded;
        settings_error_ = problem;
        settings_error_time_ = wall_time();
    }
    system_.log(false, loaded.output.empty() ? "started; no output is chosen"
                                             : "started with the output " + loaded.output);
    if (!problem.empty()) system_.log(true, problem);
    system_.watch_outputs([this] { look_at_outputs(); });
    look_at_outputs();
    dispatch_async(work_, ^{
      std::string why;
      if (!settings_.output.empty() && build(settings_, &why) != VSPK_OK) {
          set_error(why);
          retry_later();
      }
    });
}

// ---- What others ask for

State Daemon::state() {
    State s;
    s.version = system_.version;
    {
        const std::lock_guard guard(lock_);
        s.settings = settings_;
        s.rendering_used = rendering_used_;
        if (!error_.empty()) {
            s.error = error_;
            s.error_time = error_time_;
        } else if (!render_error_.empty()) {
            s.error = render_error_;
            s.error_time = render_error_time_;
        } else if (!settings_error_.empty()) {
            s.error = settings_error_;
            s.error_time = settings_error_time_;
        }
    }
    const std::lock_guard guard(router_lock_);
    if (router_) {
        vspk_status status{};
        status.size = sizeof status;
        if (vspk_router_get_status(router_, &status) == VSPK_OK) s.status = status;
    }
    return s;
}

std::vector<OutputInfo> Daemon::outputs() {
    const std::lock_guard guard(lock_);
    return outputs_;
}

void Daemon::list_outputs(std::function<void(vspk_result, std::vector<OutputInfo>)> done) {
    dispatch_async(listing_, ^{
      std::vector<OutputInfo> found;
      const vspk_result result = system_.list_outputs(&found);
      done(result, std::move(found));
    });
}

void Daemon::look_at_outputs() {
    list_outputs([this](vspk_result result, std::vector<OutputInfo> found) {
        if (result != VSPK_OK) return;
        {
            const std::lock_guard guard(lock_);
            if (found == outputs_) return;
            outputs_ = std::move(found);
        }
        changed_(kOutputsPart);
    });
}

bool Daemon::levels(vspk_levels *levels) {
    *levels = {};
    levels->size = sizeof *levels;
    const std::lock_guard guard(router_lock_);
    return router_ && vspk_router_get_levels(router_, levels) == VSPK_OK;
}

void Daemon::set(Changes changes, Done done) {
    dispatch_async(work_, ^{
      std::string why;
      const vspk_result result = change(changes, &why);
      done(result, why);
    });
}

void Daemon::import_hrtf(std::string, int file, Done done) {
    close(file);
    dispatch_async(work_, ^{
      done(VSPK_ERROR_UNSUPPORTED, "importing HRTFs is not available yet");
    });
}

void Daemon::delete_hrtf(std::string, Done done) {
    dispatch_async(work_, ^{
      done(VSPK_ERROR_ARGUMENT, "there is no such HRTF");
    });
}

// ---- Settings. From here on everything runs on work_, but the events.

vspk_result Daemon::change(const Changes &changes, std::string *why) {
    if (closing_) return *why = "the daemon ends", VSPK_ERROR_NO_DAEMON;
    const Settings old = settings_;  // only this queue changes them
    Settings next = old;
    changes.apply(&next);
    if (!next.hrtf.empty() && next.hrtf != old.hrtf)
        return *why = "there is no such HRTF", VSPK_ERROR_ARGUMENT;
    if (next.output.empty()) {
        next.output_name.clear();
    } else if (next.output != old.output) {
        // The router would wait for one that is missing.
        std::vector<OutputInfo> found;
        const vspk_result result = system_.list_outputs(&found);
        if (result != VSPK_OK) return *why = vspk_result_string(result), result;
        const OutputInfo *chosen = nullptr;
        for (const OutputInfo &o : found)
            if (o.uid == next.output) chosen = &o;
        if (!chosen) {
            *why = vspk_result_string(VSPK_ERROR_DEVICE_NOT_FOUND);
            return VSPK_ERROR_DEVICE_NOT_FOUND;
        }
        next.output_name = chosen->name;
    }
    std::string old_error;
    double old_error_time = 0;
    {
        const std::lock_guard guard(lock_);
        old_error = error_;
        old_error_time = error_time_;
    }
    const vspk_result result = apply(old, next, why);
    if (result != VSPK_OK) return result;
    if (!(next == old) && !file_.save(next)) {
        std::string ignored;
        (void)apply(next, old, &ignored);
        *why = vspk_result_string(VSPK_ERROR_SAVE);
        system_.log(true, *why);
        return VSPK_ERROR_SAVE;
    }
    {
        const std::lock_guard guard(lock_);
        settings_ = next;
        settings_error_.clear();
        if (error_ == old_error && error_time_ == old_error_time) error_.clear();
    }
    if (next.output != old.output)
        system_.log(false, next.output.empty() ? "no output is chosen any more"
                                               : "the output is now " + next.output);
    changed_(kStatePart);
    return VSPK_OK;
}

vspk_result Daemon::apply(const Settings &from, const Settings &to, std::string *why) {
    if (to.output.empty()) {
        drop_router();
        if (!from.output.empty()) hide();
        return VSPK_OK;
    }
    if (!router_ || needs_new_router(from, to)) {
        const bool had_router = router_ != nullptr;
        drop_router();
        const vspk_result result = build(to, why);
        if (result == VSPK_OK) return VSPK_OK;
        const bool asked = to.output != from.output || needs_new_router(from, to);
        if (asked && about_output(result)) {
            std::string ignored;
            if (had_router && build(from, &ignored) != VSPK_OK) {
                set_error(ignored);
                retry_later();
            }
            return result;
        }
        // Not the fault of the settings: they are taken, and the router comes when it can.
        set_error(*why);
        retry_later();
        return VSPK_OK;
    }
    if (to.output != from.output) {
        const vspk_result result = vspk_router_set_output(router_, to.output.c_str());
        if (result != VSPK_OK) return *why = vspk_result_string(result), result;
    }
    if (to.hold != from.hold) (void)vspk_router_set_hold(router_, to.hold);
    if (to.mode != from.mode || to.apps != from.apps) {
        const std::vector<const char *> apps = pointers(to.apps);
        (void)vspk_router_set_mode(router_, to.mode, apps.data(), apps.size());
    }
    if (!same_rendering(from, to)) {
        std::string error;
        const vspk_rendering used = system_.render(router_, to, &error);
        const std::lock_guard guard(lock_);
        rendering_used_ = used;
        render_error_ = error;
        render_error_time_ = wall_time();
    }
    return VSPK_OK;
}

// Makes and starts a router. There must be none.
vspk_result Daemon::build(const Settings &s, std::string *why) {
    vspk_router_config config;
    vspk_router_config_init(&config);
    const std::vector<const char *> apps = pointers(s.apps);
    config.output_uid = s.output.c_str();
    config.mode = s.mode;
    config.bundle_ids = apps.data();
    config.bundle_id_count = apps.size();
    config.hold_seconds = s.hold;
    config.buffer_frames = s.buffer;
    config.margin_frames = s.margin;
    config.wait = true;
    config.context = this;
    config.on_event = [](void *context, const vspk_event *event) {
        static_cast<Daemon *>(context)->on_event(*event);
    };
    std::pair<std::string, double> old_error;
    {
        // Before the router can report a new one.
        const std::lock_guard guard(lock_);
        old_error = {std::exchange(error_, {}), error_time_};
    }
    vspk_router *router = nullptr;
    vspk_result result = system_.create_router(&config, &router);
    std::string error;
    vspk_rendering used = VSPK_RENDERING_DOWNMIX;
    if (result == VSPK_OK) {
        // Before the start, so that nothing plays in another way first.
        used = system_.render(router, s, &error);
        result = vspk_router_start(router);
    }
    if (result != VSPK_OK) {
        vspk_router_destroy(router);
        *why = vspk_result_string(result);
        if (logged_ != *why) system_.log(true, "cannot start the router: " + *why);
        logged_ = *why;
        const std::lock_guard guard(lock_);
        std::tie(error_, error_time_) = old_error;
        return result;
    }
    logged_.clear();
    {
        const std::lock_guard guard(lock_);
        rendering_used_ = used;
        render_error_ = error;
        render_error_time_ = wall_time();
    }
    {
        const std::lock_guard guard(router_lock_);
        router_ = router;
    }
    changed_(kStatePart);
    return VSPK_OK;
}

void Daemon::drop_router() {
    vspk_router *router = nullptr;
    {
        const std::lock_guard guard(router_lock_);
        router = std::exchange(router_, nullptr);
    }
    vspk_router_destroy(router);
}

void Daemon::hide() {
    vspk_result result = VSPK_ERROR_BUSY;
    for (int i = 0; i < kPlaceTries && result == VSPK_ERROR_BUSY; i++) {
        if (i > 0) usleep(kPlacePause);
        result = system_.unconfigure();
    }
    // Another router, in another session or started by hand, needs the device.
    if (result == VSPK_ERROR_BUSY) result = VSPK_OK;
    if (result == VSPK_OK) {
        const std::lock_guard guard(lock_);
        error_.clear();
    } else {
        set_error(std::string("Virtual Speakers could not be hidden: ") +
                  vspk_result_string(result));
    }
}

void Daemon::retry_later() {
    if (retrying_ || closing_) return;
    retrying_ = true;
    const std::weak_ptr<int> alive = alive_;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW,
                                 static_cast<std::int64_t>(kRetrySeconds * NSEC_PER_SEC)),
                   work_, ^{
                     if (alive.expired()) return;
                     retrying_ = false;
                     if ( router_ || settings_.output.empty()) return;
                     std::string why;
                     if (build(settings_, &why) == VSPK_OK) return;
                     set_error(why);
                     retry_later();
                   });
}

void Daemon::set_error(const std::string &message) {
    {
        const std::lock_guard guard(lock_);
        error_ = message;
        error_time_ = wall_time();
    }
    changed_(kStatePart);
}

// On the router's queue.
void Daemon::on_event(const vspk_event &event) {
    const vspk_status &status = *event.status;
    if (event.type == VSPK_ROUTER_EVENT_ERROR) {
        system_.log(true, event.message);
        return set_error(event.message);
    }
    bool news = false;
    {
        const std::lock_guard guard(lock_);
        news = status.state != last_state_ || status.attached != last_attached_;
        last_state_ = status.state;
        last_attached_ = status.attached;
        const bool well = status.attached && (status.state == VSPK_STATE_RUNNING ||
                                              status.state == VSPK_STATE_IDLE);
        if (well && !error_.empty() && wall_time() - error_time_ > kErrorSeconds) error_.clear();
    }
    if (news)
        system_.log(false, std::string("the router is ") + state_text(status.state) +
                               (status.attached ? "" : ", without the broker"));
    changed_(kStatePart);
}

}  // namespace vspk
