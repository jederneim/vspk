// SPDX-License-Identifier: BSL-1.0
#include "wav.h"

#include <algorithm>
#include <cstring>

namespace {

constexpr std::uint32_t kHeaderSize = 44;

void put(unsigned char *at, std::uint32_t value, int bytes) {
    for (int i = 0; i < bytes; i++) at[i] = static_cast<unsigned char>(value >> 8 * i);
}

}  // namespace

bool WavWriter::open(const std::string &path) {
    close();
    file_ = std::fopen(path.c_str(), "wb");
    frames_ = 0;
    channels_ = 0;
    rate_ = 0;
    ok_ = file_ && write_header();
    return ok_;
}

bool WavWriter::write_header() {
    // Before the first samples any valid format will do.
    const std::uint32_t channels = channels_ ? channels_ : 2, rate = rate_ ? rate_ : 48000;
    const std::uint32_t frame = channels * 4;
    const auto size = static_cast<std::uint32_t>(frames_ * frame);
    unsigned char h[kHeaderSize];
    std::memcpy(h, "RIFF....WAVEfmt ....................data....", kHeaderSize);
    put(h + 4, kHeaderSize - 8 + size, 4);
    put(h + 16, 16, 4);
    put(h + 20, 3, 2);  // IEEE float
    put(h + 22, channels, 2);
    put(h + 24, rate, 4);
    put(h + 28, rate * frame, 4);
    put(h + 32, frame, 2);
    put(h + 34, 32, 2);
    put(h + 40, size, 4);
    return std::fseek(file_, 0, SEEK_SET) == 0 && std::fwrite(h, sizeof h, 1, file_) == 1;
}

// Samples are written as they are in memory: every Mac is little-endian, like the format.
bool WavWriter::write(const float *samples, std::size_t frames, std::uint32_t channels,
                      std::uint32_t rate) {
    if (!ok_) return false;
    if (channels_ == 0) {
        channels_ = channels;
        rate_ = rate;
    }
    const std::size_t frame = channels_ * sizeof(float);
    const std::uint64_t space = (0xFFFFFFFFu - kHeaderSize) / frame - frames_;
    const std::size_t count = static_cast<std::size_t>(std::min<std::uint64_t>(frames, space));
    const std::size_t written = std::fwrite(samples, frame, count, file_);
    frames_ += written;
    if (written != count) ok_ = false;
    return ok_ && count == frames;
}

bool WavWriter::close() {
    if (!file_) return ok_;
    const bool header = write_header();
    const bool closed = std::fclose(file_) == 0;
    file_ = nullptr;
    ok_ = ok_ && header && closed;
    return ok_;
}
