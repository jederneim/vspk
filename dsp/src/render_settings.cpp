// SPDX-License-Identifier: BSL-1.0
#include "render_settings.h"

#include <cstdio>

namespace vspk {

const std::vector<RenderParameter> &render_parameters() {
    using S = RenderSettings;
    static const std::vector<RenderParameter> all = {
        {"front_angle", &S::front_angle, 0, 180},
        {"side_angle", &S::side_angle, 0, 180},
        {"rear_angle", &S::rear_angle, 0, 180},
        {"elevation", &S::elevation, -90, 90},
        {"center_db", &S::center_db, -60, 20},
        {"side_db", &S::side_db, -60, 20},
        {"rear_db", &S::rear_db, -60, 20},
        {"gain", &S::gain, 0, 4},
        {"lfe_db", &S::lfe_db, -100, 20},
        {"lfe_cutoff", &S::lfe_cutoff, 40, 250},
        {"eq_amount", &S::eq_amount, 0, 1},
        {"eq_smoothing", &S::eq_smoothing, 0.05, 2},
        {"eq_limit_db", &S::eq_limit_db, 0, 30},
        {"lead_ms", &S::lead_ms, 0, 0.9},
        {"room_amount", &S::room_amount, 0, 1},
        {"room_length_ms", &S::room_length_ms, 20, 1000},
        {"box_length", &S::box_length, 2, 30},
        {"box_width", &S::box_width, 2, 30},
        {"box_height", &S::box_height, 2, 15},
        {"box_listener", &S::box_listener, 0.1, 0.9},
        {"box_ear_height", &S::box_ear_height, 0.5, 1.9},
        {"box_distance", &S::box_distance, 0.5, 10},
        {"early_order", &S::early_order, 0, 3},
        {"early_db", &S::early_db, -100, 12},
        {"wall_reflection", &S::wall_reflection, 0, 0.99},
        {"wall_damping_hz", &S::wall_damping_hz, 500, 20000},
        {"late_db", &S::late_db, -100, 12},
        {"late_start_ms", &S::late_start_ms, 1, 80},
        {"decay_low_s", &S::decay_low_s, 0.05, 3},
        {"decay_high_s", &S::decay_high_s, 0.05, 3},
        {"late_ear_correlation", &S::late_ear_correlation, 0, 1},
        {"measured_start_ms", &S::measured_start_ms, 1, 50},
        {"measured_fade_ms", &S::measured_fade_ms, 0.1, 50},
        {"measured_db", &S::measured_db, -100, 12},
    };
    return all;
}

namespace {

std::string range_problem(const RenderParameter &p, double value) {
    if (value >= p.low && value <= p.high) return "";
    char text[120];
    std::snprintf(text, sizeof text, "%s has to be from %g to %g", p.name, p.low, p.high);
    return text;
}

}  // namespace

bool set_render_parameter(RenderSettings *settings, const std::string &name, double value,
                          std::string *error) {
    for (const RenderParameter &p : render_parameters()) {
        if (name != p.name) continue;
        *error = range_problem(p, value);
        if (!error->empty()) return false;
        settings->*p.value = value;
        return true;
    }
    *error = "no such parameter: " + name;
    return false;
}

std::string settings_problem(const RenderSettings &settings) {
    for (const RenderParameter &p : render_parameters()) {
        const std::string why = range_problem(p, settings.*p.value);
        if (!why.empty()) return why;
    }
    return "";
}

}  // namespace vspk
