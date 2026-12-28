// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <dispatch/dispatch.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "messages.h"
#include "settings.h"
#include "vspk/router.h"

namespace vspk {

// What the daemon needs of the rest of the world. The tests have others.
struct DaemonSystem {
    std::function<vspk_result(const vspk_router_config *, vspk_router **)> create_router;
    std::function<vspk_result()> unconfigure;
    std::function<vspk_result(std::vector<OutputInfo> *)> list_outputs;
    // Calls the function whenever the list may have changed; null = no more, and none is running.
    std::function<void(std::function<void()>)> watch_outputs;
    // Gives a router that is not started yet, or runs, what the settings ask for. Returns what it now
    // plays with, and says in *error why that is less. May take long.
    std::function<vspk_rendering(vspk_router *, const Settings &, std::string *error)> render;
    std::function<void(bool error, const std::string &message)> log;
    std::string settings_path;
    std::string version;
};
DaemonSystem real_daemon_system();

// Owns the router and the settings (docs/SPEC.md 11). Everything slow happens on a queue of its own, so
// that the state can always be asked for. Any thread may call any function.
class Daemon {
public:
    enum Part : unsigned { kStatePart = 1, kOutputsPart = 2 };
    // `changed` comes on any queue and must not wait.
    Daemon(DaemonSystem system, std::function<void(unsigned parts)> changed);
    ~Daemon();  // stops the router; the virtual device stays

    void start();

    State state();
    // The last list; list_outputs asks the audio system and may take long.
    std::vector<OutputInfo> outputs();
    void list_outputs(std::function<void(vspk_result, std::vector<OutputInfo>)> done);
    // The levels since the last call; false if there is no router.
    bool levels(vspk_levels *levels);

    // `done` comes on the daemon's queue.
    using Done = std::function<void(vspk_result, std::string why)>;
    void set(Changes changes, Done done);
    void delete_hrtf(std::string name, Done done);
    void import_hrtf(std::string name, int file, Done done);  // closes the file

private:
    vspk_result change(const Changes &changes, std::string *why);
    vspk_result apply(const Settings &from, const Settings &to, std::string *why);
    vspk_result build(const Settings &settings, std::string *why);
    void drop_router();
    void hide();
    void keep(const Settings &settings);
    void retry_later();
    void look_at_outputs();
    void on_event(const vspk_event &event);
    void set_error(const std::string &message);

    const DaemonSystem system_;
    const std::function<void(unsigned)> changed_;
    const dispatch_queue_t work_;     // the settings and the life of the router
    const dispatch_queue_t listing_;  // the list of outputs
    SettingsFile file_;               // work_

    std::mutex router_lock_;  // for the pointer: nobody else may use the router while it goes
    vspk_router *router_ = nullptr;
    bool closing_ = false;       // work_
    std::shared_ptr<int> alive_ = std::make_shared<int>(0);  // work_: for what may come too late
    bool retrying_ = false;      // work_
    std::string logged_;         // work_: the last failed start in the log

    std::mutex lock_;  // for what follows; never held during a call to anything
    Settings settings_;
    vspk_rendering rendering_used_ = VSPK_RENDERING_DOWNMIX;
    std::string error_, settings_error_, render_error_;
    double error_time_ = 0, settings_error_time_ = 0, render_error_time_ = 0;
    std::vector<OutputInfo> outputs_;
    vspk_state last_state_ = VSPK_STATE_STOPPED;
    bool last_attached_ = false;
};

}  // namespace vspk
