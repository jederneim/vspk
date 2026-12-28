// SPDX-License-Identifier: BSL-1.0
#include "wav_reader.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>

std::optional<WavFile> read_wav(const std::string &path, std::string *error) {
    const auto fail = [error](const char *why) {
        *error = why;
        return std::nullopt;
    };
    const std::unique_ptr<std::FILE, int (*)(std::FILE *)> file(std::fopen(path.c_str(), "rb"),
                                                               std::fclose);
    if (!file) return fail("cannot open the file");
    const auto number = [](const unsigned char *at, int bytes) {
        std::uint32_t value = 0;
        for (int i = 0; i < bytes; i++) value |= static_cast<std::uint32_t>(at[i]) << 8 * i;
        return value;
    };
    unsigned char head[12];
    if (std::fread(head, sizeof head, 1, file.get()) != 1 || std::memcmp(head, "RIFF", 4) != 0 ||
        std::memcmp(head + 8, "WAVE", 4) != 0)
        return fail("not a WAV file");

    WavFile wav;
    std::uint32_t format = 0, bits = 0;
    for (;;) {
        unsigned char chunk[8];
        if (std::fread(chunk, sizeof chunk, 1, file.get()) != 1) return fail("no samples");
        const std::uint32_t size = number(chunk + 4, 4);
        if (std::memcmp(chunk, "data", 4) == 0) {
            if (wav.channels == 0) return fail("no format");
            const std::uint32_t bytes = bits / 8;
            const std::size_t frame = std::size_t{bytes} * wav.channels;
            std::vector<unsigned char> data;
            // The size may be wrong, so the file decides how much memory is needed.
            for (std::size_t left = size; left > 0;) {
                const std::size_t before = data.size(), piece = std::min<std::size_t>(left, 1 << 20);
                data.resize(before + piece);
                const std::size_t got = std::fread(data.data() + before, 1, piece, file.get());
                data.resize(before + got);
                left -= got;
                if (got < piece) break;
            }
            wav.samples.resize(data.size() / frame * wav.channels);
            for (std::size_t i = 0; i < wav.samples.size(); i++) {
                const std::uint32_t raw = number(data.data() + i * bytes, static_cast<int>(bytes))
                                          << (32 - bits);
                if (format == 3) std::memcpy(&wav.samples[i], &raw, sizeof raw);
                else
                    wav.samples[i] = static_cast<float>(static_cast<std::int32_t>(raw)) / 2147483648.0f;
            }
            return wav;
        }
        if (std::memcmp(chunk, "fmt ", 4) == 0) {
            unsigned char f[40] = {};
            const std::size_t part = std::min<std::size_t>(size, sizeof f);
            if (size < 16 || std::fread(f, part, 1, file.get()) != 1) return fail("damaged format");
            format = number(f, 2);
            if (format == 0xFFFE && size >= 26) format = number(f + 24, 2);  // extensible
            wav.channels = number(f + 2, 2);
            wav.rate = number(f + 4, 4);
            bits = number(f + 14, 2);
            const bool known = (format == 1 && (bits == 16 || bits == 24 || bits == 32)) ||
                               (format == 3 && bits == 32);
            if (!known) return fail("unsupported sample format");
            if (wav.channels == 0 || wav.channels > 64 || wav.rate == 0) return fail("damaged format");
            if (std::fseek(file.get(), static_cast<long>(size - part + size % 2), SEEK_CUR) != 0)
                return fail("damaged file");
            continue;
        }
        if (std::fseek(file.get(), static_cast<long>(size) + size % 2, SEEK_CUR) != 0)
            return fail("damaged file");
    }
}
