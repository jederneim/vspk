// SPDX-License-Identifier: BSL-1.0
//
// The two kinds of room of the IR builder (docs/SPEC.md 5.9). Both return what a room adds to the
// direct sound, on a time line where the direct sound reaches the first ear at sample `direct`.
#pragma once

#include <cstdint>

#include "head.h"

namespace vspk {

// Reflections at the walls of a box, each from its own direction, then decaying noise. seed: another
// noise for each speaker.
EarSignals synthetic_room(const Head &head, const RenderSettings &settings, const Direction &speaker,
                          std::uint32_t seed, std::size_t direct);

// The part of a measured room response that follows the direct sound, from the measured direction
// closest to the speaker. room: checked, of kind kRoom.
EarSignals measured_room(const Head &head, const Hrtf &room, const RenderSettings &settings,
                         const Direction &speaker, std::size_t direct);

}  // namespace vspk
