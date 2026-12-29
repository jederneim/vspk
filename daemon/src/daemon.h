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

#include "hrtf.h"
#include "hrtf_store.h"
#include "messages.h"
#include "rendering.h"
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
    // The speaker setup of Virtual Speakers (speaker_setup.h), on one thread at a time.
    std::function<vspk_speaker_setup()> read_setup;
    std::function<void(std::function<void()>)> watch_setup;  // as watch_outputs
    std::function<vspk_result()> reset_setup;
    // Gives a router that is not started yet, or runs, the processor that the settings ask for, as
    // Rendering::apply. May take long.
    std::function<void(vspk_router *, const Settings &, RenderingUsed)> render;
    // Reads a SOFA file in another process. May take long, but not for ever.
    std::function<std::optional<Hrtf>(int file, std::string *error)> import_hrtf;
    std::function<void(bool error, const std::string &message)> log;
    std::string settings_path;
    std::string hrtf_directory;  // of the imported ones
    std::string version;
};
DaemonSystem real_daemon_system();

// Owns the router and the settings (docs/SPEC.md 11). Everything slow happens on a queue of its own, so
// that the state can always be asked for. Any thread may call any function.
class Daemon {
public:
    enum Part : unsigned { kStatePart = 1, kOutputsPart = 2 };
    // Loads the settings. The first router is begun here too, so changes that are asked for later wait
    // for it. `changed` comes on any queue and must not wait; it may come before this returns.
    Daemon(DaemonSystem system, std::function<void(unsigned parts)> changed);
    ~Daemon();  // stops the router; the virtual device stays

    State state();
    // The last list; list_outputs asks the audio system and may take long.
    std::vector<OutputInfo> outputs();
    void list_outputs(std::function<void(vspk_result, std::vector<OutputInfo>)> done);
    // The levels since the last call; false if there is no router.
    bool levels(vspk_levels *levels);

    // `done` comes on a queue of the daemon.
    using Done = std::function<void(vspk_result, std::string why)>;
    void set(Changes changes, Done done);
    // With its values. If it is the chosen one, the shipped one is chosen from now on.
    void delete_hrtf(std::string name, Done done);
    // Replaces one with the same name, whose values stay. Closes the file.
    void import_hrtf(std::string name, int file, Done done);
    // Only when a client asks for it.
    void reset_setup(Done done);

private:
    vspk_result change(const Changes &changes, std::string *why);
    vspk_result take(Settings next, std::string *why);
    vspk_result apply(const Settings &from, const Settings &to, std::string *why);
    vspk_result keep_hrtf(const std::string &name, const Hrtf &hrtf, std::string *why);
    vspk_result drop_hrtf(const std::string &name, std::string *why);
    void list_hrtfs();
    bool has_hrtf(const std::string &name) const;
    void render(vspk_router *router, const Settings &settings);
    vspk_result build(const Settings &settings, std::string *why);
    void drop_router();
    void hide();
    void retry_later();
    void look_at_outputs();
    void look_at_setup();
    void on_event(const vspk_event &event);
    void set_error(const std::string &message);

    const DaemonSystem system_;
    const std::function<void(unsigned)> changed_;
    const dispatch_queue_t work_;     // the settings and the life of the router
    const dispatch_queue_t listing_;  // the list of outputs, and the speaker setup
    const dispatch_queue_t imports_;  // waits for the processes that read SOFA files
    SettingsFile file_;               // work_, after the constructor
    const HrtfStore store_;           // work_, for changes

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
    vspk_speaker_setup setup_ = VSPK_SPEAKERS_UNKNOWN;
    std::vector<std::string> hrtfs_;  // the imported ones; only work_ changes them
    std::uint64_t renders_ = 0;       // so that nobody listens to a processor that has been replaced
    vspk_state last_state_ = VSPK_STATE_STOPPED;
    bool last_attached_ = false;
};

}  // namespace vspk
