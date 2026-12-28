// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "impulse_responses.h"

namespace vspk {

// Degrees. Azimuth: 0 in front, 90 to the left. Elevation: 90 above.
struct Direction {
    float azimuth = 0;
    float elevation = 0;
};

// Responses at both ears for sound from many directions, in a free field (HRIR) or in a room (BRIR).
struct Hrtf {
    enum class Kind : std::uint32_t { kFreeField = 0, kRoom = 1 };

    Kind kind = Kind::kFreeField;
    std::uint32_t rate = 0;
    std::uint32_t taps = 0;
    std::vector<Direction> directions;
    std::vector<float> samples;  // [direction][ear][tap]

    const float *response(std::size_t direction, std::size_t ear) const {
        return samples.data() + (direction * kEars + ear) * taps;
    }
    float *response(std::size_t direction, std::size_t ear) {
        return samples.data() + (direction * kEars + ear) * taps;
    }
};

// The internal file format (docs/SPEC.md 5.9), little-endian:
//
//   char[8]  "VSPKHRTF"
//   uint32   version, kind, rate, directions, taps, 0
//   float32  azimuth, elevation of each direction
//   float32  samples, [direction][ear][tap]
//
// and nothing after that. Files come from outside, so everything is checked.
inline constexpr std::uint32_t kHrtfVersion = 1;
inline constexpr std::size_t kHrtfHeaderSize = 32;
inline constexpr std::uint32_t kHrtfMinRate = 8000, kHrtfMaxRate = 384000;
inline constexpr std::uint32_t kHrtfMaxDirections = 32768;
inline constexpr std::uint32_t kHrtfMinTaps = 16;
inline constexpr std::uint32_t kHrtfMaxTaps = 8192;       // free field
inline constexpr std::uint32_t kHrtfMaxRoomTaps = 262144;
inline constexpr std::size_t kHrtfMaxSamples = std::size_t{1} << 24;  // 64 MiB
inline constexpr float kHrtfMaxSample = 1e6f;

// Empty if it may be written to a file, else the reason.
std::string hrtf_problem(const Hrtf &hrtf);

// The HRTF must have no problem.
std::vector<unsigned char> encode_hrtf(const Hrtf &hrtf);

std::optional<Hrtf> decode_hrtf(const unsigned char *data, std::size_t size, std::string *error);

// Reads to the end of a file or pipe, but nothing is allocated before the header has been checked.
// With seconds > 0 it gives up after that time.
std::optional<Hrtf> read_hrtf(int descriptor, double seconds, std::string *error);
std::optional<Hrtf> read_hrtf_file(const std::string &path, std::string *error);

}  // namespace vspk
