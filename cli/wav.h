// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>

// Writes a WAV file of 32-bit float samples. A program that dies leaves a file whose header says
// that it is empty.
class WavWriter {
public:
    WavWriter() = default;
    ~WavWriter() { close(); }
    WavWriter(const WavWriter &) = delete;
    WavWriter &operator=(const WavWriter &) = delete;

    bool open(const std::string &path);
    // Interleaved. The first call decides the format. False if writing fails, or once the file is
    // as large as the format allows (4 GB).
    bool write(const float *samples, std::size_t frames, std::uint32_t channels,
               std::uint32_t rate);
    // False if anything went wrong since open().
    bool close();

    std::uint64_t frames() const { return frames_; }
    std::uint32_t rate() const { return rate_; }

private:
    bool write_header();

    std::FILE *file_ = nullptr;
    bool ok_ = false;
    std::uint32_t channels_ = 0;
    std::uint32_t rate_ = 0;
    std::uint64_t frames_ = 0;
};
