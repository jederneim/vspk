// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

struct RunOptions {
    std::string device;
    std::uint32_t margin = 256;
    float gain = 0.5f;
    std::string stats;   // empty = none, - = standard output
    std::string record;  // empty = none
    std::optional<double> duration;
    bool check = false;
};

struct Options {
    enum class Command { kDevices, kRun, kStatus, kDump, kUnconfigure, kHelp };
    Command command = Command::kHelp;
    bool json = false;
    RunOptions run;
    double seconds = 0;
    std::string file;
};

extern const char kUsage[];

// Empty if the arguments (without the program's name) are wrong; *error says why.
std::optional<Options> parse_options(const std::vector<std::string> &arguments,
                                     std::string *error);
