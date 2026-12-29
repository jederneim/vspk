// SPDX-License-Identifier: BSL-1.0
#include "options.h"

#include <cmath>
#include <cstdlib>

#include "control.h"

const char kUsage[] =
    "usage: vspk devices [--json]             list the outputs that a router can use\n"
    "       vspk status [--json]              what the driver, the router and the daemon are doing\n"
    "       vspk set [options]                change the settings of the daemon\n"
    "       vspk daemon                       started by launchd: plays in the background\n"
    "       vspk unconfigure                  hide Virtual Speakers\n"
    "       vspk import-hrtf < IN.sofa > OUT  convert an HRTF\n"
#if VSPK_DEV_COMMANDS
    "       vspk run --device UID [options]   run the router until it is interrupted\n"
    "       vspk dump --seconds S OUT.wav     record what apps play, 8 channels\n"
    "       vspk render --hrtf FILE [options] IN.wav OUT.wav   what binaural rendering makes of a\n"
    "                                         file; \"vspk render\" alone lists the options\n"
    "Options of run:\n"
    "  --mode MODE          when the output runs: on-demand (default; while something plays;\n"
    "                       cuts off the beginning of a sound), always, or apps (always while\n"
    "                       one of the apps runs, else on demand)\n"
    "  --app BUNDLE_ID      an app for --mode apps; repeatable\n"
    "  --hold SECONDS       how long the output goes on after a sound, default 10\n"
    "  --control PIPE       take commands from a named pipe (- = standard input), one per line:\n"
    "                       mode always, mode on-demand, mode apps BUNDLE_ID..., hold SECONDS,\n"
    "                       gain G\n"
    "  --margin FRAMES      latency margin, default 256\n"
    "  --buffer SIZE        IO buffer of the output: low-latency, standard, stable or 14 to 16384\n"
    "                       frames, default as it is (usually 512); twice this is part of the\n"
    "                       latency\n"
    "  --gain G             downmix gain, default 0.5\n"
    "  --stats FILE         JSON Lines: a record per second and per event (- = standard output)\n"
    "  --record FILE.wav    also write the final two channels to a file\n"
    "  --duration SECONDS   stop by itself\n"
    "  --check              fail on late or lost frames, output restarts or a wrong latency\n"
#endif
    "Options of set; what is not named stays as it is:\n"
    "  --device UID|none    the output; none hides Virtual Speakers\n"
    "  --mode MODE          when the output runs: on-demand (while something plays; cuts off the\n"
    "                       beginning of a sound), always, or apps (always while one of the apps\n"
    "                       runs, else on demand)\n"
    "  --app BUNDLE_ID      an app for the mode apps; repeatable, and replaces the list; or none\n"
    "  --hold SECONDS       how long the output goes on after a sound\n"
    "  --buffer SIZE        IO buffer of the output: low-latency, standard (default) or stable,\n"
    "                       5, 10 or 20 ms, or 14 to 16384 frames at every rate\n"
    "  --margin FRAMES      latency margin\n"
    "  --rendering R        binaural or downmix\n"
    "  --hrtf NAME|FILE.sofa  for binaural; a file is imported first; default = the shipped one\n"
    "  --room AMOUNT        0 to 1, for binaural; every HRTF has its own, and its own angles\n"
    "  --angles F,S,R       of the front (5 to 60), side (60 to 120) and rear speakers (120 to\n"
    "                       175 degrees), for binaural; default = 30,100,145\n"
    "Exit codes: 0 success, 1 runtime error, 2 usage, 3 refused by the broker, 4 another router is\n"
    "running, 5 device not found"
#if VSPK_DEV_COMMANDS
    ", 6 --check failed"
#endif
    ".\n";

namespace {

#if VSPK_DEV_COMMANDS
std::optional<double> number(const std::string &text, double low, double high) {
    char *end = nullptr;
    const double value = std::strtod(text.c_str(), &end);
    if (text.empty() || *end || !(value >= low && value <= high)) return std::nullopt;
    return value;
}
#endif

class Parser {
public:
    Parser(const std::vector<std::string> &arguments, std::string *error)
        : arguments_(arguments), error_(error) {}

    std::optional<Options> parse() {
        if (arguments_.empty()) return fail("a command is missing");
        const std::string &command = arguments_[next_++];
        if (command == "-h" || command == "--help" || command == "help") return options_;
        if (command == "devices" || command == "status") {
            options_.command = command == "devices" ? Options::Command::kDevices
                                                    : Options::Command::kStatus;
            while (next_ < arguments_.size()) {
                if (arguments_[next_++] != "--json") return unexpected();
                options_.json = true;
            }
            return options_;
        }
        if (command == "unconfigure") {
            options_.command = Options::Command::kUnconfigure;
            if (next_++ < arguments_.size()) return unexpected();
            return options_;
        }
        if (command == "daemon") {
            options_.command = Options::Command::kDaemon;
            if (next_++ < arguments_.size()) return unexpected();
            return options_;
        }
        if (command == "set") {
            options_.command = Options::Command::kSet;
            const std::optional<SetOptions> set =
                parse_set({arguments_.begin() + 1, arguments_.end()}, error_);
            if (!set) return std::nullopt;
            options_.set = *set;
            return options_;
        }
        if (command == "import-hrtf") {
            options_.command = Options::Command::kImportHrtf;
            if (next_++ < arguments_.size()) return unexpected();
            return options_;
        }
#if VSPK_DEV_COMMANDS
        if (command == "render") {
            options_.command = Options::Command::kRender;
            options_.arguments.assign(arguments_.begin() + 1, arguments_.end());
            return options_;
        }
        if (command == "dump") return parse_dump();
        if (command == "run") return parse_run();
#endif
        return fail("unknown command: " + command);
    }

private:
    std::nullopt_t fail(const std::string &why) {
        *error_ = why;
        return std::nullopt;
    }
    std::nullopt_t unexpected() { return fail("unexpected: " + arguments_[next_ - 1]); }

#if VSPK_DEV_COMMANDS
    // The value of the option just read. Without one it leaves an error.
    bool value(std::string *out) {
        if (next_ >= arguments_.size() || arguments_[next_].empty()) {
            fail(arguments_[next_ - 1] + " needs a value");
            return false;
        }
        *out = arguments_[next_++];
        return true;
    }
    bool value(double low, double high, double *out) {
        const std::string option = arguments_[next_ - 1];
        std::string text;
        if (!value(&text)) return false;
        const std::optional<double> v = number(text, low, high);
        if (!v) {
            fail(option + ": not a valid value: " + text);
            return false;
        }
        *out = *v;
        return true;
    }

    std::optional<Options> parse_dump() {
        options_.command = Options::Command::kDump;
        while (next_ < arguments_.size()) {
            const std::string &a = arguments_[next_++];
            if (a == "--seconds") {
                if (!value(0.001, 86400, &options_.seconds)) return std::nullopt;
            } else if (a.empty() || a[0] == '-' || !options_.file.empty()) {
                return unexpected();
            } else {
                options_.file = a;
            }
        }
        if (options_.seconds == 0) return fail("dump needs --seconds");
        if (options_.file.empty()) return fail("dump needs a file");
        return options_;
    }

    std::optional<Options> parse_run() {
        options_.command = Options::Command::kRun;
        RunOptions &run = options_.run;
        while (next_ < arguments_.size()) {
            const std::string &a = arguments_[next_++];
            double v = 0;
            std::string text;
            if (a == "--device") {
                if (!value(&run.device)) return std::nullopt;
            } else if (a == "--stats") {
                if (!value(&run.stats)) return std::nullopt;
            } else if (a == "--record") {
                if (!value(&run.record)) return std::nullopt;
            } else if (a == "--check") {
                run.check = true;
            } else if (a == "--margin") {
                if (!value(0, 16384, &v)) return std::nullopt;
                if (v != std::floor(v)) return fail("--margin: not a whole number");
                run.margin = static_cast<std::uint32_t>(v);
            } else if (a == "--buffer") {
                if (!value(&text)) return std::nullopt;
                const std::optional<BufferOption> buffer = parse_buffer(text);
                if (!buffer) return fail("--buffer: not a valid value: " + text);
                run.buffer = *buffer;
            } else if (a == "--gain") {
                if (!value(0, 16, &v)) return std::nullopt;
                run.gain = static_cast<float>(v);
            } else if (a == "--duration") {
                if (!value(0, 1e7, &v)) return std::nullopt;
                run.duration = v;
            } else if (a == "--mode") {
                if (!value(&text)) return std::nullopt;
                const std::optional<vspk_mode> mode = parse_mode(text);
                if (!mode) return fail("--mode: not a mode: " + text);
                run.mode = *mode;
            } else if (a == "--app") {
                if (!value(&text)) return std::nullopt;
                run.apps.push_back(text);
            } else if (a == "--hold") {
                if (!value(0, VSPK_MAX_HOLD_SECONDS, &run.hold)) return std::nullopt;
            } else if (a == "--control") {
                if (!value(&run.control)) return std::nullopt;
            } else {
                return unexpected();
            }
        }
        if (run.device.empty()) return fail("run needs --device; vspk devices lists them");
        if (run.mode == VSPK_MODE_APPS && run.apps.empty()) return fail("--mode apps needs --app");
        if (run.mode != VSPK_MODE_APPS && !run.apps.empty())
            return fail("--app belongs to --mode apps");
        return options_;
    }
#endif

    const std::vector<std::string> &arguments_;
    std::string *error_;
    std::size_t next_ = 0;
    Options options_;
};

}  // namespace

std::optional<Options> parse_options(const std::vector<std::string> &arguments,
                                     std::string *error) {
    return Parser(arguments, error).parse();
}
