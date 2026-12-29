// SPDX-License-Identifier: BSL-1.0
#include "daemon.h"

#include <mach-o/dyld.h>
#include <os/log.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <climits>
#include <memory>
#include <tuple>
#include <utility>

#include "import_process.h"
#include "plist_file.h"
#include "speaker_setup.h"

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
    return a.rendering == b.rendering &&
           (a.rendering == VSPK_RENDERING_DOWNMIX ||
            // The shipped one may have to stand in for the chosen one, now or at another rate.
            (a.hrtf == b.hrtf && a.values == b.values && a.values_of("") == b.values_of("")));
}

// Without links; empty if it is not known.
std::string own_path() {
    char path[PATH_MAX], real[PATH_MAX];
    std::uint32_t size = sizeof path;
    return _NSGetExecutablePath(path, &size) == 0 && realpath(path, real) ? real : "";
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
    const auto setup = std::make_shared<SpeakerSetup>();
    s.read_setup = [setup] { return setup->read(); };
    s.watch_setup = [setup](std::function<void()> changed) { setup->watch(std::move(changed)); };
    s.reset_setup = [setup] { return setup->reset(); };
    // The executable lies in the app, at Contents/MacOS/vspk.
    const std::string program = own_path();
    const std::string contents = program.substr(0, program.rfind("/MacOS/"));
    s.hrtf_directory = support_file("hrtf");
    s.render = [rendering = std::make_shared<Rendering>(contents + "/Resources/hrtf", s.hrtf_directory)](
                   vspk_router *router, const Settings &settings, RenderingUsed used) {
        rendering->apply(router, settings, std::move(used));
    };
    s.import_hrtf = [program](int file, std::string *error) {
        return import_hrtf(program, file, error);
    };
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
      imports_(dispatch_queue_create("vspk.daemon.imports", DISPATCH_QUEUE_SERIAL)),
      file_(system_.settings_path),
      store_(system_.hrtf_directory) {
    std::string problem;
    // Nobody else is here yet.
    settings_ = file_.load(&problem);
    settings_error_ = problem;
    settings_error_time_ = wall_time();
    list_hrtfs();
    system_.log(false, settings_.output.empty() ? "started; no output is chosen"
                                                : "started with the output " + settings_.output);
    if (!problem.empty()) system_.log(true, problem);
    // The first on this queue, so that a change finds the router that it changes.
    dispatch_async(work_, ^{
      std::string why;
      if (!settings_.output.empty() && build(settings_, &why) != VSPK_OK) {
          set_error(why);
          retry_later();
      }
    });
    // The audio system may not answer, and clients should not wait for it.
    dispatch_async(listing_, ^{
      system_.watch_outputs([this] { look_at_outputs(); });
      system_.watch_setup([this] { look_at_setup(); });
    });
    look_at_outputs();
    look_at_setup();
}

Daemon::~Daemon() {
    dispatch_sync(listing_, ^{
      system_.watch_outputs(nullptr);
      system_.watch_setup(nullptr);
    });
    dispatch_sync(imports_, ^{
    });
    dispatch_sync(work_, ^{
      closing_ = true;
      alive_.reset();
      drop_router();
    });
    dispatch_sync(listing_, ^{
    });
    dispatch_release(work_);
    dispatch_release(listing_);
    dispatch_release(imports_);
}

// ---- What others ask for

State Daemon::state() {
    State s;
    s.version = system_.version;
    {
        const std::lock_guard guard(lock_);
        s.settings = settings_;
        s.rendering_used = rendering_used_;
        s.speaker_setup = setup_;
        s.settings.others.clear();
        s.hrtfs.push_back({kShippedHrtf, true, settings_.values_of("")});
        for (const std::string &name : hrtfs_)
            s.hrtfs.push_back({name, false, settings_.values_of(name)});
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

void Daemon::look_at_setup() {
    dispatch_async(listing_, ^{
      const vspk_speaker_setup now = system_.read_setup();
      {
          const std::lock_guard guard(lock_);
          if (now == setup_) return;
          setup_ = now;
      }
      changed_(kStatePart);
    });
}

void Daemon::reset_setup(Done done) {
    dispatch_async(listing_, ^{
      const vspk_result result = system_.reset_setup();
      if (result == VSPK_ERROR_DEVICE_NOT_FOUND) return done(result, "Virtual Speakers is hidden");
      if (result != VSPK_OK) return done(result, "macOS refuses the speaker setup");
      // So that whoever asked finds it in the state.
      look_at_setup();
      dispatch_async(listing_, ^{
        done(VSPK_OK, "");
      });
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

void Daemon::import_hrtf(std::string name, int file, Done done) {
    dispatch_async(imports_, ^{
      std::string error;
      const auto hrtf = std::make_shared<std::optional<Hrtf>>();
      if (same_name(name, kShippedHrtf)) error = "this is the name of the default HRTF";
      else *hrtf = system_.import_hrtf(file, &error);
      close(file);
      dispatch_async(work_, ^{
        std::string why = error;
        const vspk_result result = *hrtf ? keep_hrtf(name, **hrtf, &why) : VSPK_ERROR_ARGUMENT;
        done(result, why);
      });
    });
}

void Daemon::delete_hrtf(std::string name, Done done) {
    dispatch_async(work_, ^{
      std::string why;
      const vspk_result result = drop_hrtf(name, &why);
      done(result, why);
    });
}

// ---- HRTFs. From here on everything runs on work_, but what the router reports.

void Daemon::list_hrtfs() {
    std::vector<std::string> names = store_.names();
    const std::lock_guard guard(lock_);
    hrtfs_ = std::move(names);
}

bool Daemon::has_hrtf(const std::string &name) const {
    return std::find(hrtfs_.begin(), hrtfs_.end(), name) != hrtfs_.end();
}

vspk_result Daemon::keep_hrtf(const std::string &name, const Hrtf &hrtf, std::string *why) {
    *why = store_.save(name, hrtf);
    if (!why->empty()) return VSPK_ERROR_SAVE;
    list_hrtfs();
    system_.log(false, "imported the HRTF " + name);
    if (router_ && settings_.rendering == VSPK_RENDERING_BINAURAL && settings_.hrtf == name)
        render(router_, settings_);
    changed_(kStatePart);
    return VSPK_OK;
}

vspk_result Daemon::drop_hrtf(const std::string &name, std::string *why) {
    if (name == kShippedHrtf) return *why = "the default HRTF stays", VSPK_ERROR_ARGUMENT;
    if (!has_hrtf(name)) return *why = "there is no such HRTF", VSPK_ERROR_ARGUMENT;
    const Settings old = settings_;
    Settings next = old;
    if (next.hrtf == name) next.choose_hrtf("");
    next.others.erase(name);
    // First the settings, since they can be taken back.
    if (!(next == old)) {
        const vspk_result result = take(std::move(next), why);
        if (result != VSPK_OK) return result;
    }
    *why = store_.remove(name);
    if (!why->empty()) {
        std::string ignored;
        if (!(settings_ == old)) (void)take(old, &ignored);
        return VSPK_ERROR_SAVE;
    }
    list_hrtfs();
    system_.log(false, "deleted the HRTF " + name);
    changed_(kStatePart);
    return VSPK_OK;
}

void Daemon::render(vspk_router *router, const Settings &settings) {
    std::uint64_t number = 0;
    {
        const std::lock_guard guard(lock_);
        number = ++renders_;
    }
    system_.render(router, settings, [this, number](vspk_rendering used, const std::string &error) {
        bool new_error = false;
        {
            const std::lock_guard guard(lock_);
            new_error = error != render_error_;
            if (number != renders_ || (used == rendering_used_ && !new_error)) return;
            rendering_used_ = used;
            render_error_ = error;
            if (new_error) render_error_time_ = wall_time();
        }
        if (new_error && !error.empty()) system_.log(true, error);
        changed_(kStatePart);
    });
}

// ---- Settings

vspk_result Daemon::change(const Changes &changes, std::string *why) {
    Changes wanted = changes;
    if (wanted.hrtf == kShippedHrtf) wanted.hrtf = "";
    if (wanted.of_hrtf == kShippedHrtf) wanted.of_hrtf = "";
    Settings next = settings_;  // only this queue changes them
    // The chosen one may be missing.
    if (const auto &of = wanted.of_hrtf; of && !of->empty() && *of != next.hrtf && !has_hrtf(*of))
        return *why = "there is no such HRTF", VSPK_ERROR_ARGUMENT;
    wanted.apply(&next);
    if (!next.hrtf.empty() && next.hrtf != settings_.hrtf) {
        if (!has_hrtf(next.hrtf)) return *why = "there is no such HRTF", VSPK_ERROR_ARGUMENT;
        std::string damage;
        if (!read_hrtf_file(store_.path(next.hrtf), &damage)) {
            *why = "the HRTF " + next.hrtf + " cannot be used: " + damage;
            return VSPK_ERROR_ARGUMENT;
        }
    }
    return take(std::move(next), why);
}

// Uses and saves them, or leaves everything as it was.
vspk_result Daemon::take(Settings next, std::string *why) {
    if (closing_) return *why = "the daemon ends", VSPK_ERROR_NO_DAEMON;
    const Settings old = settings_;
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
        {
            const std::lock_guard guard(lock_);
            render_error_.clear();
        }
        if (!from.output.empty()) hide();
        return VSPK_OK;
    }
    if (!router_ || needs_new_router(from, to)) {
        const bool had_router = router_ != nullptr;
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
    if (!same_rendering(from, to)) render(router_, to);
    return VSPK_OK;
}

// Makes and starts a router, in place of the one there is: two would not get a place at the broker, and
// render() takes the processor away from the first.
vspk_result Daemon::build(const Settings &s, std::string *why) {
    drop_router();
    vspk_router_config config;
    vspk_router_config_init(&config);
    const std::vector<const char *> apps = pointers(s.apps);
    config.output_uid = s.output.c_str();
    config.mode = s.mode;
    config.bundle_ids = apps.data();
    config.bundle_id_count = apps.size();
    config.hold_seconds = s.hold;
    config.buffer = s.buffer.step;
    config.buffer_frames = s.buffer.frames;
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
    if (result == VSPK_OK) {
        // Before the start, so that nothing plays in another way first.
        render(router, s);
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
