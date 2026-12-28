// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "vspk/router.h"

struct RunOptions {
    std::string device;
    vspk_mode mode = VSPK_MODE_ON_DEMAND;
    std::vector<std::string> apps;
    double hold = 10;
    std::string control;  // empty = none, - = standard input
    std::uint32_t margin = 256;
    std::uint32_t buffer = 0;  // 0 = as it is
    float gain = 0.5f;
    std::string stats;   // empty = none, - = standard output
    std::string record;  // empty = none
    std::optional<double> duration;
    bool check = false;
};

struct Options {
    enum class Command { kDevices, kRun, kStatus, kDump, kUnconfigure, kImportHrtf, kRender, kHelp };
    Command command = Command::kHelp;
    bool json = false;
    RunOptions run;
    double seconds = 0;
    std::string file;
    std::vector<std::string> arguments;  // of render, which reads them itself
    bool room = false;  // of import-hrtf
};

extern const char kUsage[];

// Empty if the arguments (without the program's name) are wrong; *error says why.
std::optional<Options> parse_options(const std::vector<std::string> &arguments,
                                     std::string *error);
