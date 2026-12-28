// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

struct WavFile {
    std::uint32_t channels = 0;
    std::uint32_t rate = 0;
    std::vector<float> samples;  // interleaved
    std::size_t frames() const { return channels ? samples.size() / channels : 0; }
};

// Reads a whole file: 16, 24 or 32 bits, or 32-bit float. A file cut short gives what is there.
std::optional<WavFile> read_wav(const std::string &path, std::string *error);
