// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <string>
#include <vector>

namespace vspk {

enum class RoomKind { kNone, kSynthetic, kMeasured };

// Everything about the sound of the binaural rendering that is a matter of taste (docs/SPEC.md 5.9).
// The defaults are provisional until they have been judged by ear.
struct RenderSettings {
    // Speakers. The angles are those of the left one of a pair.
    double front_angle = 30;
    double side_angle = 100;
    double rear_angle = 145;
    double elevation = 0;
    double center_db = 0;
    double side_db = 0;
    double rear_db = 0;

    // A stereo sound is as loud as with a downmix of this gain.
    double gain = 0.5;

    double lfe_db = 0;  // 0: in each ear as loud as a front speaker in the downmix
    double lfe_cutoff = 120;

    // Diffuse-field equalization.
    double eq_amount = 1;
    double eq_smoothing = 0.33;  // octaves
    double eq_limit_db = 12;

    double lead_ms = 0.5;  // before the first sound: the declared latency

    RoomKind room = RoomKind::kSynthetic;
    double room_amount = 0.5;  // 0 none, 1 as calculated or measured
    double room_length_ms = 300;

    // Synthetic room: a box with the listener in it, facing one of the walls.
    double box_length = 6;
    double box_width = 4.5;
    double box_height = 2.7;
    double box_listener = 0.45;  // from the front wall, part of the length
    double box_ear_height = 1.2;
    double box_distance = 1.8;   // of the speakers
    double early_order = 2;      // most reflections on the way, 0 to 3
    double early_db = 0;
    double wall_reflection = 0.6;     // part of the pressure
    double wall_damping_hz = 6000;    // -3 dB per reflection
    double late_db = -10;             // relative to the theory for this box
    double late_start_ms = 12;        // half of the fade-in
    double decay_low_s = 0.3;         // reverberation time (60 dB) up to 250 Hz
    double decay_high_s = 0.15;       // at 8 kHz
    double late_ear_correlation = 1;  // 0: independent noise in the ears, 1: as in a diffuse field

    // Measured room: what is used of it starts after the direct sound.
    double measured_start_ms = 3;
    double measured_fade_ms = 1;
    double measured_db = 0;
};

// The numbers above by name, for tools and tests.
struct RenderParameter {
    const char *name;
    double RenderSettings::*value;
    double low, high;
};
const std::vector<RenderParameter> &render_parameters();

// False, with a reason, if there is no such parameter or the value is out of its range.
bool set_render_parameter(RenderSettings *settings, const std::string &name, double value,
                          std::string *error);

// Empty if all values are in their ranges, else the reason.
std::string settings_problem(const RenderSettings &settings);

}  // namespace vspk
