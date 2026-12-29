// SPDX-License-Identifier: BSL-1.0
//
// The command line (docs/SPEC.md 7).
#include "options.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>

#include "check.h"
#include "control.h"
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
    CHECK(good({"import-hrtf"}).command == Command::kImportHrtf);
    bad({"import-hrtf", "--room"});
    bad({"import-hrtf", "in.sofa"});
    CHECK((good({"render", "--hrtf", "a", "b"}).arguments == Arguments{"--hrtf", "a", "b"}));
    CHECK(good({"render"}).command == Command::kRender);
    bad({"play"});
    bad({""});
    bad({"--json"});
    bad({"devices", "more"});
    bad({"devices", "--verbose"});
    bad({"status", "more"});
    bad({"unconfigure", "--json"});
    bad({"unconfigure", "now"});
    CHECK(std::string(kUsage).find("vspk") != std::string::npos);
    for (const char *word : {"devices", "run", "status", "set", "daemon", "--rendering", "--hrtf", "--room", "--angles", "dump", "unconfigure", "--device", "--mode",
                             "--app", "--hold", "--control", "--margin", "--gain", "--stats",
                             "--record", "--duration", "--check", "import-hrtf", "render"})
        CHECK(std::string(kUsage).find(word) != std::string::npos);
}

SetOptions set(Arguments more) {
    more.insert(more.begin(), "set");
    const Options options = good(more);
    CHECK(options.command == Command::kSet);
    return options.set;
}

void test_set() {
    CHECK(good({"daemon"}).command == Command::kDaemon);
    bad({"daemon", "--json"});
    const SetOptions one = set({"--hold", "0"});
    CHECK(one.hold == 0.0 && !one.device && !one.mode && !one.apps && !one.buffer && !one.margin);
    CHECK(!one.rendering && !one.hrtf && !one.room && !one.angles && one.sofa.empty());
    const SetOptions all =
        set({"--device", "a:b", "--mode", "apps", "--app", "one", "--app", "two", "--buffer", "64",
             "--margin", "0", "--rendering", "downmix", "--hrtf", "My ears", "--room", "0.25"});
    CHECK(all.device == "a:b" && all.mode == VSPK_MODE_APPS && all.buffer->frames == 64u);
    CHECK(all.buffer->step == VSPK_BUFFER_FRAMES);
    CHECK((*all.apps == Arguments{"one", "two"}) && all.margin == 0u && all.room == 0.25);
    CHECK(all.rendering == VSPK_RENDERING_DOWNMIX && all.hrtf == "My ears" && all.sofa.empty());
    CHECK(set({"--device", "none"}).device == "" && set({"--app", "none"}).apps->empty());
    CHECK(set({"--mode", "on-demand"}).mode == VSPK_MODE_ON_DEMAND);
    CHECK(set({"--mode", "always"}).mode == VSPK_MODE_ALWAYS);
    CHECK(set({"--rendering", "binaural"}).rendering == VSPK_RENDERING_BINAURAL);
    CHECK(set({"--hrtf", "default"}).hrtf == "");
    for (const auto &[text, step] : {std::pair{"low-latency", VSPK_BUFFER_LOW_LATENCY}, {"standard", VSPK_BUFFER_STANDARD},
                                     {"stable", VSPK_BUFFER_STABLE}, {"0", VSPK_BUFFER_STANDARD}})
        CHECK(set({"--buffer", text}).buffer->step == step);
    CHECK(run({"--buffer", "stable"}).run.buffer.step == VSPK_BUFFER_STABLE);
    const SetOptions file = set({"--hrtf", "some dir/My ears.sofa"});
    CHECK(file.hrtf == "My ears" && file.sofa == "some dir/My ears.sofa");
    bad({"set"});
    bad({"set", "--json"});
    bad({"set", "--device"});
    bad({"set", "--device", ""});
    bad({"set", "--mode", "sometimes"});
    bad({"set", "--hold", "-1"});
    bad({"set", "--hold", "86401"});
    bad({"set", "--buffer", "13"});
    bad({"set", "--buffer", "64.5"});
    bad({"set", "--buffer", "Standard"});
    bad({"set", "--buffer", "middle"});
    bad({"set", "--margin", "x"});
    bad({"set", "--rendering", "stereo"});
    bad({"set", "--room", "1.1"});
    const auto angles = [](const char *text) { return *set({"--angles", text}).angles; };
    CHECK(angles("22,100,150").front == 22 && angles("22,100,150").side == 100);
    CHECK(angles("5,60,120.5").rear == 120.5 && angles("60,120,175").rear == 175);
    CHECK(angles("default").front == 30 && angles("default").side == 100 && angles("default").rear == 145);
    for (const char *wrong : {"30", "30,100", "30,100,145,0", "30,100,", ",,", "4.9,100,145", "60.1,100,145",
                              "30,59,145", "30,121,145", "30,100,119", "30,100,176", "nan,100,145", "a,b,c",
                              "30;100;145", "30,100,145 x", "Default"})
        bad({"set", "--angles", wrong});
    bad({"set", "--gain", "1"});
}

void test_run() {
    const Options defaults = run({});
    CHECK(defaults.command == Command::kRun && defaults.run.device == "uid");
    CHECK(defaults.run.margin == 256 && defaults.run.gain == 0.5f && !defaults.run.check);
    CHECK(defaults.run.stats.empty() && defaults.run.record.empty() && !defaults.run.duration);

    const Options all = run({"--mode", "always", "--margin", "128", "--gain", "0.25", "--stats", "-",
                             "--record", "out file.wav", "--duration", "1.5", "--check"});
    CHECK(all.run.margin == 128 && all.run.gain == 0.25f && all.run.stats == "-");
    CHECK(all.run.mode == VSPK_MODE_ALWAYS);
    CHECK(all.run.record == "out file.wav" && all.run.duration == 1.5 && all.run.check);
    CHECK(defaults.run.mode == VSPK_MODE_ON_DEMAND && defaults.run.apps.empty());
    CHECK(defaults.run.hold == 10 && defaults.run.control.empty());
    CHECK(run({"--mode", "on-demand", "--hold", "0.5"}).run.mode == VSPK_MODE_ON_DEMAND);
    CHECK(run({"--mode", "on-demand", "--hold", "0.5"}).run.hold == 0.5);
    CHECK(run({"--hold", "0"}).run.hold == 0 && run({"--control", "-"}).run.control == "-");
    const Options apps = run({"--app", "com.example.one", "--mode", "apps", "--app", "two"});
    CHECK(apps.run.mode == VSPK_MODE_APPS);
    CHECK((apps.run.apps == Arguments{"com.example.one", "two"}));
    CHECK(run({"--margin", "0"}).run.margin == 0);
    CHECK(defaults.run.buffer.frames == 0 && defaults.run.buffer.step == VSPK_BUFFER_FRAMES);
    CHECK(run({"--buffer", "64"}).run.buffer.frames == 64);
    for (const char *buffer : {"0", "13", "16385", "64.5", "x"}) bad_run({"--buffer", buffer});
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
         {"--mode", "--app", "--hold", "--control", "--margin", "--gain", "--stats", "--record",
          "--duration"})
        bad_run({option});
    bad_run({"--mode", "sometimes"});
    bad_run({"--mode", "apps"});
    bad_run({"--app", "com.example.app"});
    bad_run({"--mode", "on-demand", "--app", "com.example.app"});
    for (const char *hold : {"-1", "x", "", "1s", "nan", "inf", "86401"})
        bad_run({"--hold", hold});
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

void test_control() {
    const auto parsed = [](const std::string &line) {
        const std::optional<ControlCommand> command = parse_control(line);
        CHECK(command);
        CHECK(command->mode.has_value() + command->hold.has_value() + command->gain.has_value() == 1);
        return *command;
    };
    CHECK(parsed("mode always").mode == VSPK_MODE_ALWAYS);
    CHECK(parsed("  mode\ton-demand ").mode == VSPK_MODE_ON_DEMAND);
    const ControlCommand apps = parsed("mode apps com.example.one two");
    CHECK(apps.mode == VSPK_MODE_APPS && (apps.apps == Arguments{"com.example.one", "two"}));
    CHECK(parsed("hold 2.5").hold == 2.5 && parsed("hold 0").hold == 0);
    CHECK(parsed("gain 0.25").gain == 0.25f && !parsed("hold 1").gain);
    for (const char *bad : {"gain", "gain x", "gain -1", "gain 17", "gain 1 2", "gain nan"})
        CHECK(!parse_control(bad));
    for (const char *line : {"", " ", "mode", "mode apps", "mode always x", "mode sometimes", "hold",
                             "hold x", "hold -1", "hold nan", "hold 1 2", "hold 1e9", "stop now"})
        CHECK(!parse_control(line));
}

// Lines arrive one by one, however they were written, and also from several writers.
void test_control_pipe() {
    char directory[] = "/tmp/vspk-options-test.XXXXXX";
    CHECK(mkdtemp(directory));
    const std::string pipe = std::string(directory) + "/pipe", file = pipe + ".txt";
    CHECK(mkfifo(pipe.c_str(), 0600) == 0);
    std::mutex lock;
    std::vector<std::string> lines;
    const auto count = [&] {
        const std::lock_guard guard(lock);
        return lines.size();
    };
    {
        ControlReader reader;
        CHECK(reader.open(pipe, [&](const std::string &line) {
            const std::lock_guard guard(lock);
            lines.push_back(line);
        }));
        for (const char *part : {"mode al", "ways\nhold 3\n", "hold 4\nhal", "f\n"}) {
            const int out = open(pipe.c_str(), O_WRONLY);
            CHECK(write(out, part, strlen(part)) == static_cast<ssize_t>(strlen(part)));
            close(out);
            usleep(20000);
        }
        for (int i = 0; i < 1000 && count() < 4; i++) usleep(5000);
    }
    CHECK((lines == Arguments{"mode always", "hold 3", "hold 4", "half"}));

    std::fclose(std::fopen(file.c_str(), "w"));
    CHECK(!ControlReader().open(file, nullptr) && !ControlReader().open(pipe + "x", nullptr));
    unlink(pipe.c_str());
    unlink(file.c_str());
    rmdir(directory);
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
    test_set();
    test_run();
    test_control();
    test_control_pipe();
    test_dump();
    return 0;
}
