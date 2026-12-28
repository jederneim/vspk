// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "set.h"
#include "vspk/router.h"

#ifndef VSPK_DEV_COMMANDS
#error "VSPK_DEV_COMMANDS must be 0 or 1 (docs/SPEC.md 7.1)"
#endif

#if VSPK_DEV_COMMANDS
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
#endif

struct Options {
    enum class Command {
        kDevices,
        kStatus,
        kUnconfigure,
        kDaemon,
        kSet,
        kImportHrtf,
#if VSPK_DEV_COMMANDS
        kRun,
        kDump,
        kRender,
#endif
        kHelp
    };
    Command command = Command::kHelp;
    bool json = false;
    SetOptions set;
    bool room = false;  // of import-hrtf
#if VSPK_DEV_COMMANDS
    RunOptions run;
    double seconds = 0;
    std::string file;
    std::vector<std::string> arguments;  // of render, which reads them itself
#endif
};

extern const char kUsage[];

// Empty if the arguments (without the program's name) are wrong; *error says why.
std::optional<Options> parse_options(const std::vector<std::string> &arguments,
                                     std::string *error);
