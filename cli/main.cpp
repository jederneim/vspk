// SPDX-License-Identifier: BSL-1.0
//
// The command line router and the daemon (docs/SPEC.md 7). Uses only the libraries' C APIs.

#include <cstdio>
#include <string>
#include <vector>

#include "daemon_command.h"
#include "exit_code.h"
#include "options.h"
#include "set.h"
#include "sofa.h"
#include "stats.h"
#include "vspk/router.h"
#if VSPK_DEV_COMMANDS
#include "render.h"
#include "run.h"
#endif

namespace {

int fail(vspk_result result) {
    std::fprintf(stderr, "vspk: %s\n", vspk_result_string(result));
    return exit_code(result);
}

std::string list(const uint32_t *rates, std::size_t count) {
    std::string text;
    for (std::size_t i = 0; i < count; i++)
        text += (i ? "," : "") + std::to_string(rates[i]);
    return text;
}

int devices(bool json) {
    std::string lines;
    const auto add_json = [](void *context, const vspk_output *o) {
        auto *text = static_cast<std::string *>(context);
        *text += text->empty() ? "\n  " : ",\n  ";
        *text += "{\"uid\":" + json_string(o->uid) + ",\"name\":" + json_string(o->name) +
                 ",\"rate\":" + std::to_string(o->rate) + ",\"rates\":[" +
                 list(o->rates, o->rate_count) +
                 "],\"has_input\":" + (o->has_input ? "true" : "false") + "}";
    };
    const auto add_text = [](void *context, const vspk_output *o) {
        *static_cast<std::string *>(context) +=
            std::string(o->uid) + "\n    " + o->name + ", " + std::to_string(o->rate) +
            " Hz (offers " + list(o->rates, o->rate_count) + ")" +
            (o->has_input ? ", has an input" : "") + "\n";
    };
    const vspk_result result =
        json ? vspk_list_outputs(add_json, &lines) : vspk_list_outputs(add_text, &lines);
    if (result != VSPK_OK) return fail(result);
    if (json) lines = "[" + lines + (lines.empty() ? "]\n" : "\n]\n");
    std::fputs(lines.c_str(), stdout);
    return kExitOk;
}

int status(bool json) {
    vspk_monitor *monitor = nullptr;
    vspk_system_status s{};
    s.size = sizeof s;
    vspk_result result = vspk_monitor_open(&monitor);
    if (result == VSPK_OK) result = vspk_monitor_get_status(monitor, &s);
    vspk_monitor_close(monitor);
    if (result != VSPK_OK) return fail(result);

    // The same content in both forms: key and JSON value.
    std::vector<std::pair<const char *, std::string>> fields;
    const auto flag = [](bool value) { return std::string(value ? "true" : "false"); };
    fields.emplace_back("protocol", std::to_string(s.protocol_version));
    fields.emplace_back("configured", flag(s.configured));
    fields.emplace_back("rate", std::to_string(s.sample_rate));
    fields.emplace_back("rates", "[" + list(s.rates, s.rate_count) + "]");
    fields.emplace_back("reported_latency", std::to_string(s.reported_latency_frames));
    fields.emplace_back("driver_pid", std::to_string(s.driver_pid));
    fields.emplace_back("router_pid", std::to_string(s.router_pid));
    fields.emplace_back("monitors", std::to_string(s.monitors));
    fields.emplace_back("io_running", flag(s.io_running));
    fields.emplace_back("volume_gain", json_number(static_cast<double>(s.volume_gain), 6));
    fields.emplace_back("muted", flag(s.muted));
    fields.emplace_back("virtual_rate", json_number(s.virtual_rate, 0));
    fields.emplace_back("clock_ppm", json_number(s.clock_ppm, 3));
    if (s.router_pid != 0) {
        fields.emplace_back("mode", json_string(mode_name(s.mode)));
        fields.emplace_back("state", json_string(state_name(s.state)));
        fields.emplace_back("target", std::to_string(s.target_latency_frames));
        fields.emplace_back("latency", json_number(static_cast<double>(s.latency_frames), 2));
        fields.emplace_back("late", std::to_string(s.late_frames));
        fields.emplace_back("lost", std::to_string(s.lost_frames));
        fields.emplace_back("skipped", std::to_string(s.skipped_frames));
        fields.emplace_back("clipped", std::to_string(s.clipped_samples));
        fields.emplace_back("restarts", std::to_string(s.output_restarts));
    }
    std::string text;
    for (const auto &[key, value] : fields) {
        if (json) text += (text.empty() ? "{\"" : ",\"") + std::string(key) + "\":" + value;
        else text += std::string(key) + "=" + value + "\n";
    }
    // The daemon's part.
    std::string daemon;
    for (const auto &[key, value] : daemon_fields()) {
        if (json) daemon += (daemon.empty() ? "{\"" : ",\"") + key + "\":" + value;
        else daemon += "daemon." + key + "=" + value + "\n";
    }
    if (json) text += ",\"daemon\":" + (daemon.empty() ? "null" : daemon + "}") + "}\n";
    else text += daemon.empty() ? "daemon=null\n" : daemon;
    std::fputs(text.c_str(), stdout);
    return kExitOk;
}

int unconfigure() {
    const vspk_result result = vspk_unconfigure();
    return result == VSPK_OK ? kExitOk : fail(result);
}

}  // namespace

int main(int argc, char **argv) {
    std::string error;
    const std::optional<Options> options =
        parse_options(std::vector<std::string>(argv + 1, argv + argc), &error);
    if (!options) {
        std::fprintf(stderr, "vspk: %s\n%s", error.c_str(), kUsage);
        return kExitUsage;
    }
    switch (options->command) {
    case Options::Command::kHelp: std::fputs(kUsage, stdout); return kExitOk;
    case Options::Command::kDevices: return devices(options->json);
    case Options::Command::kStatus: return status(options->json);
    case Options::Command::kUnconfigure: return unconfigure();
    case Options::Command::kDaemon: return run_daemon();
    case Options::Command::kSet: return set_settings(options->set);
    case Options::Command::kImportHrtf:
        return vspk::import_hrtf_main(options->room ? vspk::Hrtf::Kind::kRoom
                                                    : vspk::Hrtf::Kind::kFreeField);
#if VSPK_DEV_COMMANDS
    case Options::Command::kDump: return dump(options->seconds, options->file);
    case Options::Command::kRender: return render(options->arguments);
    case Options::Command::kRun: return run_router(options->run);
#endif
    }
    return kExitError;
}
