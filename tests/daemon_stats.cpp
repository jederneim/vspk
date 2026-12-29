// SPDX-License-Identifier: BSL-1.0
//
// Writes what the daemon tells its clients about its router as `vspk run --stats` would, for router_stats.py.
// `mode`, `state` and so on are those of the router; `error` and `rendering` are the daemon's.
//
//   vspk-daemon-stats FILE [SECONDS]        without SECONDS until it is killed
//
// The state comes once a second and at every change. A new sound, another state and another restart
// become events of their own, before the status they were seen in.
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <string>

#include "stats.h"
#include "vspk/control.h"

namespace {

struct Writer {
    std::FILE *file = nullptr;
    bool seen = false;
    vspk_status before{};

    void write(vspk_event_type type, const vspk_control_state &state, const char *message) {
        vspk_event event{};
        event.type = type;
        event.status = state.status;
        event.message = message;
        std::string line = stats_line(event);
        line.pop_back();
        line += ",\"rendering\":";
        line += state.rendering_used == VSPK_RENDERING_BINAURAL ? "\"binaural\"" : "\"downmix\"";
        line += ",\"error\":" + (state.error ? json_string(state.error) : std::string("null")) + "}\n";
        std::fputs(line.c_str(), file);
        std::fflush(file);
    }
    void take(const vspk_control_state &state) {
        if (!state.status) {  // the next one is another router
            seen = false;
            return;
        }
        const vspk_status &s = *state.status;
        if (seen && s.seconds < before.seconds) seen = false;
        if (s.state != (seen ? before.state : VSPK_STATE_STOPPED))
            write(VSPK_ROUTER_EVENT_STATE, state, state_name(s.state));
        if (s.output_restarts != (seen ? before.output_restarts : 0))
            write(VSPK_ROUTER_EVENT_RESTARTED, state, state.error ? state.error : "output restarted");
        if (s.start_number != (seen ? before.start_number : 0))
            write(VSPK_ROUTER_EVENT_SOUND_STARTED, state, "");
        // More than one a second would count a mean of the latency twice.
        if (!seen || s.seconds - written >= 0.5) {
            write(VSPK_ROUTER_EVENT_STATUS, state, "");
            written = s.seconds;
        }
        before = s;
        seen = true;
    }
    double written = 0;
};

}  // namespace

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    Writer writer;
    writer.file = std::fopen(argv[1], "w");
    if (!writer.file) return 1;
    vspk_control_callbacks callbacks{};
    callbacks.size = sizeof callbacks;
    callbacks.context = &writer;
    callbacks.on_state = [](void *context, const vspk_control_state *state) {
        static_cast<Writer *>(context)->take(*state);
    };
    vspk_control *control = nullptr;
    if (vspk_control_open(&callbacks, &control) != VSPK_OK) return 1;
    if (argc > 2) usleep(static_cast<useconds_t>(std::atof(argv[2]) * 1e6));
    else for (;;) pause();
    vspk_control_close(control);
    std::fclose(writer.file);
    return 0;
}
