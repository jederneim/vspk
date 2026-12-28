// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <array>
#include <optional>
#include <string>

#include "hrtf.h"
#include "impulse_responses.h"
#include "render_settings.h"

namespace vspk {

inline constexpr double kBuilderMinRate = 8000, kBuilderMaxRate = 192000;

// What M9 wants to know about a result.
struct BuildInfo {
    // The largest output of each ear for input within -1 .. 1: the sum of all magnitudes.
    std::array<double, kEars> worst_case = {};
    // The room's energy relative to the direct sound, by channel, both ears together, in dB.
    std::array<double, VSPK_CHANNELS> room_db = {};
    double seconds = 0;  // the longest response
};

// Computes the responses for the convolver (docs/SPEC.md 5.9). Takes a while and allocates: never on
// the render thread. The same input gives the same result.
//
// hrtf: a free-field HRTF without a problem (hrtf_problem). room: one of kind kRoom, needed only for
// RoomKind::kMeasured, else it may be null. Empty, with a reason, if it cannot be done.
std::optional<ImpulseResponses> build_impulse_responses(const Hrtf &hrtf, const Hrtf *room,
                                                        const RenderSettings &settings, double rate,
                                                        std::string *error,
                                                        BuildInfo *info = nullptr);

}  // namespace vspk
