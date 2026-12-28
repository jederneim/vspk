// SPDX-License-Identifier: BSL-1.0
//
//   wav_reader_test DIRECTORY     for its files
#include "wav_reader.h"

#include <sys/stat.h>
#include <unistd.h>

#include <cmath>
#include <cstdio>
#include <random>

#include "check.h"

namespace {

std::string path;

std::string number(std::uint32_t value, int bytes) {
    std::string s;
    for (int i = 0; i < bytes; i++) s += static_cast<char>(value >> 8 * i);
    return s;
}
std::string chunk(const std::string &name, const std::string &content) {
    return name + number(static_cast<std::uint32_t>(content.size()), 4) + content +
           (content.size() % 2 ? std::string(1, '\0') : "");
}
std::string format(std::uint32_t tag, std::uint32_t channels, std::uint32_t rate, std::uint32_t bits) {
    return number(tag, 2) + number(channels, 2) + number(rate, 4) +
           number(rate * channels * bits / 8, 4) + number(channels * bits / 8, 2) + number(bits, 2);
}
std::string riff(const std::string &chunks) {
    return "RIFF" + number(static_cast<std::uint32_t>(chunks.size() + 4), 4) + "WAVE" + chunks;
}
std::optional<WavFile> read(const std::string &content) {
    std::FILE *const file = std::fopen(path.c_str(), "wb");
    CHECK(file && std::fwrite(content.data(), 1, content.size(), file) == content.size());
    CHECK(std::fclose(file) == 0);
    std::string error;
    auto wav = read_wav(path, &error);
    CHECK(wav.has_value() == error.empty());
    return wav;
}

void formats() {
    // The same four values, -1, -0.5, 0.5 and 0, as two frames of two channels.
    const auto same = [](const std::optional<WavFile> &wav) {
        return wav && wav->channels == 2 && wav->rate == 44100 && wav->frames() == 2 &&
               wav->samples == std::vector<float>{-1, -0.5f, 0.5f, 0};
    };
    const auto pcm = [](int bytes) {
        std::string s;
        for (const std::uint32_t v : {0x80000000u, 0xC0000000u, 0x40000000u, 0u})
            s += number(v >> (32 - 8 * bytes), bytes);
        return s;
    };
    for (const int bytes : {2, 3, 4})
        CHECK(same(read(riff(chunk("fmt ", format(1, 2, 44100, 8u * static_cast<unsigned>(bytes))) +
                             chunk("data", pcm(bytes))))));
    const std::string floats = number(0xBF800000, 4) + number(0xBF000000, 4) + number(0x3F000000, 4) +
                               number(0, 4);
    CHECK(same(read(riff(chunk("fmt ", format(3, 2, 44100, 32)) + chunk("data", floats)))));
    // Extensible, with other chunks around, one of them of odd length.
    const std::string extension = number(22, 2) + number(16, 2) + number(3, 4) + number(1, 2) +
                                  std::string(14, 'g');
    CHECK(same(read(riff(chunk("JUNK", "odd") + chunk("fmt ", format(0xFFFE, 2, 44100, 16) + extension) +
                         chunk("LIST", "more") + chunk("data", pcm(2)) + chunk("end ", "")))));
    // Cut short: what is there, in whole frames.
    const std::string whole = riff(chunk("fmt ", format(1, 2, 44100, 16)) + chunk("data", pcm(2)));
    const auto part = read(whole.substr(0, whole.size() - 1));
    CHECK(part && part->frames() == 1);
}

void refused() {
    const std::string good = format(1, 2, 44100, 16), samples(8, 'x');
    CHECK(!read(""));
    CHECK(!read("RIFFxxxxWAVE"));
    CHECK(!read(riff(chunk("data", samples))));
    CHECK(!read(riff(chunk("fmt ", good))));
    CHECK(!read(riff(chunk("fmt ", good.substr(0, 14)) + chunk("data", samples))));
    for (const std::string &bad : {format(1, 0, 44100, 16), format(1, 65, 44100, 16), format(1, 2, 0, 16),
                                   format(1, 2, 44100, 8), format(3, 2, 44100, 64), format(2, 2, 44100, 16)})
        CHECK(!read(riff(chunk("fmt ", bad) + chunk("data", samples))));
    std::string error;
    CHECK(!read_wav(path + ".missing", &error) && !error.empty());
}

void damaged() {
    std::mt19937 generator(1);
    const std::string good = riff(chunk("LIST", "abc") + chunk("fmt ", format(1, 8, 48000, 24)) +
                                  chunk("data", std::string(2400, 'x')));
    int accepted = 0;
    for (int i = 0; i < 3000; i++) {
        std::string s = good;
        for (unsigned n = 1 + generator() % 4; n-- > 0;)
            s[generator() % 70] = static_cast<char>(generator());
        s.resize(generator() % 4 ? s.size() : generator() % s.size());
        accepted += read(s).has_value();
    }
    CHECK(accepted > 100 && accepted < 2900);
}

}  // namespace

int main(int argc, char **argv) {
    CHECK(argc == 2);
    (void)mkdir(argv[1], 0755);
    path = std::string(argv[1]) + "/reader.wav";
    formats();
    refused();
    damaged();
    unlink(path.c_str());
    return 0;
}
