// SPDX-License-Identifier: BSL-1.0
//
// `vspk set` and the daemon's part of `vspk status` (docs/SPEC.md 7): clients of the daemon.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "vspk/control.h"

// The IO buffer: a step, or a number of frames.
struct BufferOption {
    vspk_buffer step = VSPK_BUFFER_FRAMES;
    std::uint32_t frames = 0;
};
// "low-latency", "standard", "stable" or 14 to 16384.
std::optional<BufferOption> parse_buffer(const std::string &text);

// What is not named stays as it is.
struct SetOptions {
    std::optional<std::string> device;  // empty = none
    std::optional<vspk_mode> mode;
    std::optional<std::vector<std::string>> apps;
    std::optional<double> hold;
    std::optional<BufferOption> buffer;
    std::optional<std::uint32_t> margin;
    std::optional<vspk_rendering> rendering;
    std::optional<std::string> hrtf;  // empty = the one that is shipped
    std::string sofa;                 // a file to import first; hrtf is then the name for it
    std::optional<double> room;
    struct Angles {
        double front = VSPK_FRONT_ANGLE_DEFAULT;
        double side = VSPK_SIDE_ANGLE_DEFAULT;
        double rear = VSPK_REAR_ANGLE_DEFAULT;
    };
    std::optional<Angles> angles;
};

// Empty if the arguments after `set` are wrong; *error says why.
std::optional<SetOptions> parse_set(const std::vector<std::string> &arguments, std::string *error);

int set_settings(const SetOptions &options);

// Key and JSON value; empty if there is no daemon.
std::vector<std::pair<std::string, std::string>> daemon_fields();
