// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <string>

#include "vspk/router.h"

// A JSON string with its quotes.
std::string json_string(const std::string &text);

// A JSON number, null if it is not finite.
std::string json_number(double value, int decimals);

// One line for the statistics file (docs/SPEC.md 7), without the newline.
std::string stats_line(const vspk_event &event);

const char *state_name(vspk_state state);
const char *mode_name(vspk_mode mode);

// A step of the buffer; null for VSPK_BUFFER_FRAMES.
const char *buffer_step_name(vspk_buffer step);

// The judgement of --check, from the events of a run.
class Check {
public:
    // The largest deviation of a one-second mean from the target.
    static constexpr double kMaxLatencyError = 0.001;  // seconds
    // How long an output may start, at the beginning or after it was idle.
    static constexpr int kMaxStarting = 2;  // seconds

    void add(const vspk_event &event);

    // What went wrong, one line each; empty if nothing did.
    std::string failures(const vspk_status &last) const;

    // Largest deviation, in frames and seconds, with its sign.
    double worst_frames() const { return worst_frames_; }
    double worst_seconds() const { return worst_seconds_; }

private:
    bool played_ = false;  // since it was idle
    bool idled_ = false;
    int starting_ = 0;     // for how many seconds in a row
    std::string trouble_;  // the first
    double worst_frames_ = 0;
    double worst_seconds_ = 0;
};
