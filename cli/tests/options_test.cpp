// SPDX-License-Identifier: BSL-1.0
//
// The command line (docs/SPEC.md 7).
#include "options.h"

#include <cmath>

#include "check.h"
#include "exit_code.h"

namespace {

using Command = Options::Command;
using Arguments = std::vector<std::string>;

std::string text(const Arguments &arguments) {
    std::string all = "vspk";
    for (const std::string &argument : arguments) all += " '" + argument + "'";
    return all;
}

Options good(const Arguments &arguments) {
    std::string error;
    const std::optional<Options> options = parse_options(arguments, &error);
    if (!options) std::fprintf(stderr, "refused: %s: %s\n", text(arguments).c_str(), error.c_str());
    CHECK(options);
    return *options;
}
void bad(const Arguments &arguments) {
    std::string error;
    const std::optional<Options> options = parse_options(arguments, &error);
    if (options) std::fprintf(stderr, "accepted: %s\n", text(arguments).c_str());
    CHECK(!options);
    CHECK(!error.empty());
}
Options run(Arguments more) {
    more.insert(more.begin(), {"run", "--device", "uid"});
    return good(more);
}
void bad_run(Arguments more) {
    more.insert(more.begin(), {"run", "--device", "uid"});
    bad(more);
}

void test_commands() {
    CHECK(good({"devices"}).command == Command::kDevices && !good({"devices"}).json);
    CHECK(good({"devices", "--json"}).json);
    CHECK(good({"status"}).command == Command::kStatus && !good({"status"}).json);
    CHECK(good({"status", "--json"}).json);
    CHECK(good({"unconfigure"}).command == Command::kUnconfigure);
    CHECK(good({"--help"}).command == Command::kHelp);
    bad({"play"});
    bad({""});
    bad({"--json"});
    bad({"devices", "more"});
    bad({"devices", "--verbose"});
    bad({"status", "more"});
    bad({"unconfigure", "--json"});
    bad({"unconfigure", "now"});
    CHECK(std::string(kUsage).find("vspk") != std::string::npos);
    for (const char *word : {"devices", "run", "status", "dump", "unconfigure", "--device", "--mode",
                             "--margin", "--gain", "--stats", "--record", "--duration", "--check"})
        CHECK(std::string(kUsage).find(word) != std::string::npos);
}

void test_run() {
    const Options defaults = run({});
    CHECK(defaults.command == Command::kRun && defaults.run.device == "uid");
    CHECK(defaults.run.margin == 256 && defaults.run.gain == 0.5f && !defaults.run.check);
    CHECK(defaults.run.stats.empty() && defaults.run.record.empty() && !defaults.run.duration);

    const Options all = run({"--mode", "always", "--margin", "128", "--gain", "0.25", "--stats", "-",
                             "--record", "out file.wav", "--duration", "1.5", "--check"});
    CHECK(all.run.margin == 128 && all.run.gain == 0.25f && all.run.stats == "-");
    CHECK(all.run.record == "out file.wav" && all.run.duration == 1.5 && all.run.check);
    CHECK(run({"--margin", "0"}).run.margin == 0);
    CHECK(run({"--gain", "0"}).run.gain == 0 && run({"--gain", "16"}).run.gain == 16);
    // Options in any order, and a UID as Core Audio makes them.
    const std::string uid = "AppleUSBAudioEngine:Maker:Some DAC:00001:1";
    const Options other = good({"run", "--check", "--device", uid});
    CHECK(other.run.check && other.run.device == uid);

    bad({"run"});
    bad({"run", "--check"});
    bad({"run", "--device"});
    bad({"run", "--device", ""});
    for (const char *option :
         {"--mode", "--margin", "--gain", "--stats", "--record", "--duration"})
        bad_run({option});
    // Until M5
    bad_run({"--mode", "on-demand"});
    bad_run({"--mode", "apps"});
    bad_run({"--mode", "sometimes"});
    bad_run({"--json"});
    bad_run({"--unknown"});
    bad_run({"more"});
    for (const char *margin : {"-1", "x", "", "12x", "1.5", " ", "4294967296", "99999999999999999999"})
        bad_run({"--margin", margin});
    for (const char *gain : {"-0.1", "16.1", "x", "", "1x", "nan", "inf", "1e99"})
        bad_run({"--gain", gain});
    for (const char *duration : {"-1", "x", "", "1s", "nan", "inf"})
        bad_run({"--duration", duration});
}

void test_dump() {
    const Options options = good({"dump", "--seconds", "2.5", "ring.wav"});
    CHECK(options.command == Command::kDump && options.seconds == 2.5 && options.file == "ring.wav");
    CHECK(good({"dump", "ring.wav", "--seconds", "2"}).file == "ring.wav");
    bad({"dump"});
    bad({"dump", "ring.wav"});
    bad({"dump", "--seconds", "2"});
    bad({"dump", "--seconds", "ring.wav"});
    bad({"dump", "--seconds", "2", "a.wav", "b.wav"});
    for (const char *seconds : {"0", "-1", "x", "", "nan", "inf"})
        bad({"dump", "--seconds", seconds, "ring.wav"});
}

}  // namespace

int main() {
    static_assert(exit_code(VSPK_OK) == 0 && exit_code(VSPK_ERROR_OUTPUT) == 1);
    static_assert(exit_code(VSPK_ERROR_NO_BROKER) == 1 && exit_code(VSPK_ERROR_REFUSED) == 3);
    static_assert(exit_code(VSPK_ERROR_BUSY) == 4 && exit_code(VSPK_ERROR_DEVICE_NOT_FOUND) == 5);
    static_assert(kExitUsage == 2 && kExitCheckFailed == 6);
    test_commands();
    test_run();
    test_dump();
    return 0;
}
