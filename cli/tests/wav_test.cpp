// SPDX-License-Identifier: BSL-1.0
//
//   wav_test DIRECTORY     leaves two.wav and eight.wav there for wav_test.py
#include "wav.h"

#include <signal.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <string>
#include <vector>

#include "check.h"

namespace {

std::vector<unsigned char> read_file(const std::string &path) {
    std::FILE *const file = std::fopen(path.c_str(), "rb");
    CHECK(file);
    std::vector<unsigned char> bytes(1 << 22);
    bytes.resize(std::fread(bytes.data(), 1, bytes.size(), file));
    std::fclose(file);
    return bytes;
}
std::uint32_t u32(const std::vector<unsigned char> &b, std::size_t at) {
    CHECK(at + 4 <= b.size());
    std::uint32_t v = 0;
    for (std::size_t i = 4; i-- > 0;) v = v << 8 | b[at + i];
    return v;
}
bool named(const std::vector<unsigned char> &b, std::size_t at, const char *name) {
    return at + 4 <= b.size() && std::memcmp(&b[at], name, 4) == 0;
}
// Where the samples begin; *size is what their chunk says.
std::size_t find_samples(const std::vector<unsigned char> &b, std::uint32_t *size) {
    CHECK(named(b, 0, "RIFF") && named(b, 8, "WAVE"));
    std::size_t at = 12;
    while (!named(b, at, "data")) at += 8 + u32(b, at + 4) + u32(b, at + 4) % 2;
    *size = u32(b, at + 4);
    return at + 8;
}

float sample(std::size_t frame, std::uint32_t channel) {
    return static_cast<float>(frame % 4096) / 4096 - static_cast<float>(channel) / 8;
}

void write_and_read(const std::string &path, std::uint32_t channels, std::uint32_t rate) {
    WavWriter writer;
    CHECK(writer.open(path));
    CHECK(writer.frames() == 0);
    std::size_t frames = 0;
    for (const std::size_t count : {1u, 511u, 0u, 1000u}) {
        std::vector<float> block;
        for (std::size_t f = 0; f < count; f++)
            for (std::uint32_t c = 0; c < channels; c++) block.push_back(sample(frames + f, c));
        CHECK(writer.write(block.data(), count, channels, rate));
        frames += count;
    }
    CHECK(writer.frames() == frames && writer.rate() == rate);
    CHECK(writer.close());

    const std::vector<unsigned char> bytes = read_file(path);
    std::uint32_t size = 0;
    const std::size_t at = find_samples(bytes, &size);
    CHECK(size == frames * channels * 4 && at + size == bytes.size());
    CHECK(u32(bytes, 4) == bytes.size() - 8);
    CHECK(named(bytes, 12, "fmt "));
    CHECK((u32(bytes, 20) & 0xFFFF) == 3 || (u32(bytes, 20) & 0xFFFF) == 0xFFFE);
    CHECK(u32(bytes, 20) >> 16 == channels && u32(bytes, 24) == rate);
    CHECK(u32(bytes, 28) == rate * channels * 4);
    CHECK(u32(bytes, 32) == (32u << 16 | channels * 4));
    for (std::size_t f = 0; f < frames; f++) {
        for (std::uint32_t c = 0; c < channels; c++) {
            const std::uint32_t bits = u32(bytes, at + (f * channels + c) * 4);
            CHECK(vspk_bits_f32(bits) == sample(f, c));
        }
    }
}

// A program that dies leaves a file whose header says that it is empty.
void test_death(const std::string &path) {
    const pid_t child = fork();
    if (child == 0) {
        WavWriter writer;
        const std::vector<float> block(2 * 65536, 0.5f);
        const bool ok = writer.open(path) && writer.write(block.data(), 65536, 2, 48000);
        _exit(ok ? 0 : 1);
    }
    int status = -1;
    CHECK(waitpid(child, &status, 0) == child && status == 0);
    const std::vector<unsigned char> bytes = read_file(path);
    std::uint32_t size = 1;
    CHECK(bytes.size() > 1000);
    (void)find_samples(bytes, &size);
    CHECK(size == 0);
    CHECK(unlink(path.c_str()) == 0);
}

void test_failures(const std::string &directory) {
    const float silence[2] = {};
    WavWriter writer;
    CHECK(!writer.open(directory + "/missing/file.wav"));
    CHECK(!writer.open(directory));
    CHECK(!writer.write(silence, 1, 2, 48000));

    // The disk is full: some call has to say so.
    const std::string path = directory + "/full.wav";
    signal(SIGXFSZ, SIG_IGN);
    rlimit old;
    CHECK(getrlimit(RLIMIT_FSIZE, &old) == 0);
    const rlimit small = {100000, old.rlim_max};
    CHECK(setrlimit(RLIMIT_FSIZE, &small) == 0);
    const std::vector<float> block(2 * 65536);
    CHECK(writer.open(path));
    (void)writer.write(block.data(), 65536, 2, 48000);
    CHECK(!writer.close());
    CHECK(setrlimit(RLIMIT_FSIZE, &old) == 0);
    unlink(path.c_str());
}

}  // namespace

int main(int argc, char **argv) {
    CHECK(argc == 2);
    const std::string directory = argv[1];
    (void)mkdir(directory.c_str(), 0755);
    write_and_read(directory + "/two.wav", 2, 44100);
    write_and_read(directory + "/eight.wav", 8, 192000);
    write_and_read(directory + "/two.wav", 2, 48000);  // replaces the longer or equal old one
    test_death(directory + "/dead.wav");
    test_failures(directory);
    return 0;
}
