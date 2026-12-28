// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <dispatch/dispatch.h>

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "vspk/router.h"

// Commands to a running router (docs/SPEC.md 7), one per line:
//   mode always | mode on-demand | mode apps BUNDLE_ID... | hold SECONDS | gain G
struct ControlCommand {
    std::optional<vspk_mode> mode;
    std::vector<std::string> apps;
    std::optional<double> hold;
    std::optional<float> gain;  // of the downmix
};

// Empty if the line is wrong.
std::optional<ControlCommand> parse_control(const std::string &line);

std::optional<vspk_mode> parse_mode(const std::string &name);

// Reads lines from a named pipe that exists, or from standard input (-), on a queue of its own.
class ControlReader {
public:
    ControlReader() = default;
    // No line is handed over any more when this returns.
    ~ControlReader();
    ControlReader(const ControlReader &) = delete;
    ControlReader &operator=(const ControlReader &) = delete;

    // False if it cannot be opened, or is neither a pipe nor standard input.
    bool open(const std::string &path, std::function<void(const std::string &)> on_line);

private:
    void read();

    int file_ = -1;
    dispatch_queue_t queue_ = nullptr;
    dispatch_source_t source_ = nullptr;
    std::string rest_;
    std::function<void(const std::string &)> on_line_;
};
