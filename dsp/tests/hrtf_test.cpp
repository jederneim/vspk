// SPDX-License-Identifier: BSL-1.0
//
// The internal HRTF format against damaged and random data.

#include "hrtf.h"

#include <signal.h>
#include <time.h>
#include <unistd.h>

#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "check.h"

namespace {

using vspk::Hrtf;
using Bytes = std::vector<unsigned char>;

std::mt19937 generator(1);

Hrtf example() {
    Hrtf hrtf;
    hrtf.rate = 48000;
    hrtf.taps = 32;
    hrtf.directions = {{0, 0}, {30, 0}, {330, 0}, {359.9f, -90}, {180, 90}};
    std::uniform_real_distribution<float> uniform(-1, 1);
    hrtf.samples.resize(5 * 2 * 32);
    for (float &x : hrtf.samples) x = uniform(generator);
    return hrtf;
}

bool same(const Hrtf &a, const Hrtf &b) {
    return a.kind == b.kind && a.rate == b.rate && a.taps == b.taps && a.samples == b.samples &&
           a.directions.size() == b.directions.size() &&
           std::memcmp(a.directions.data(), b.directions.data(), a.directions.size() * 8) == 0;
}

// Through a pipe, in pieces.
std::optional<Hrtf> through_pipe(const Bytes &data, std::string *error) {
    int ends[2];
    CHECK(pipe(ends) == 0);
    std::thread writer([&] {
        for (std::size_t done = 0; done < data.size();) {
            const std::size_t piece = std::min<std::size_t>(data.size() - done, 100);
            if (write(ends[1], data.data() + done, piece) != static_cast<ssize_t>(piece)) break;
            done += piece;
        }
        close(ends[1]);
    });
    auto result = vspk::read_hrtf(ends[0], 10, error);
    close(ends[0]);  // the writer may have more
    writer.join();
    return result;
}

// Both readers have to agree.
std::optional<Hrtf> decode(const Bytes &data) {
    std::string error, pipe_error;
    auto result = vspk::decode_hrtf(data.data(), data.size(), &error);
    CHECK(result.has_value() == error.empty());
    if (result) CHECK(vspk::hrtf_problem(*result).empty());
    const auto piped = through_pipe(data, &pipe_error);
    CHECK(piped.has_value() == result.has_value());
    CHECK(piped.has_value() == pipe_error.empty());
    if (piped) CHECK(same(*piped, *result));
    return result;
}

void round_trip() {
    const Hrtf hrtf = example();
    const Bytes data = vspk::encode_hrtf(hrtf);
    CHECK(data.size() == 32 + 5 * 8 + 5 * 2 * 32 * 4);
    const auto back = decode(data);
    CHECK(back && same(*back, hrtf));
}

void refused() {
    const Bytes good = vspk::encode_hrtf(example());
    for (std::size_t size = 0; size < good.size(); size += size < 80 ? 1 : 97)
        CHECK(!decode(Bytes(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(size))));
    Bytes longer = good;
    longer.push_back(0);
    CHECK(!decode(longer));

    const auto with = [&good](std::size_t at, auto value) {
        Bytes data = good;
        std::memcpy(data.data() + at, &value, sizeof value);
        return data;
    };
    CHECK(!decode(with(0, 'X')));
    // version, kind, rate, directions, taps, zero
    for (const std::uint32_t value : {0u, 2u, 0xffffffffu}) CHECK(!decode(with(8, value)));
    for (const std::uint32_t value : {2u, 0xffffffffu}) CHECK(!decode(with(12, value)));
    for (const std::uint32_t value : {0u, 7999u, 384001u, 0xffffffffu})
        CHECK(!decode(with(16, value)));
    for (const std::uint32_t value : {0u, 4u, 6u, 32768u, 32769u, 0x80000000u, 0xffffffffu})
        CHECK(!decode(with(20, value)));
    for (const std::uint32_t value : {0u, 15u, 31u, 33u, 8192u, 8193u, 0x80000000u, 0xffffffffu})
        CHECK(!decode(with(24, value)));
    CHECK(!decode(with(28, 1u)));
    // Sizes whose product has 0 in its lower 32 bits.
    Bytes product = with(20, 0x10000u);
    const std::uint32_t taps = 0x10000u;
    std::memcpy(product.data() + 24, &taps, 4);
    CHECK(!decode(product));

    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float infinity = std::numeric_limits<float>::infinity();
    for (const float value : {nan, infinity, -1.0f, 360.0f}) CHECK(!decode(with(32, value)));
    for (const float value : {nan, -infinity, -90.1f, 90.1f}) CHECK(!decode(with(36, value)));
    for (const float value : {nan, infinity, -infinity, 1.1e6f})
        for (const std::size_t at : {std::size_t{72}, good.size() - 4})
            CHECK(!decode(with(at, value)));
    Bytes silent = good;
    std::fill(silent.begin() + 72, silent.end(), static_cast<unsigned char>(0));
    CHECK(!decode(silent));
}

void damaged() {
    const Bytes good = vspk::encode_hrtf(example());
    std::string error;
    int accepted = 0;
    for (int i = 0; i < 100000; i++) {
        Bytes data = good;
        const int changes = 1 + static_cast<int>(generator() % 4);
        for (int c = 0; c < changes; c++) {
            // Half of them in the header.
            const std::size_t at = generator() % (generator() % 2 ? 32 : data.size());
            data[at] = static_cast<unsigned char>(generator());
        }
        if (generator() % 8 == 0) data.resize(generator() % (2 * data.size()));
        const auto result = vspk::decode_hrtf(data.data(), data.size(), &error);
        if (!result) continue;
        accepted++;
        CHECK(vspk::hrtf_problem(*result).empty());
    }
    CHECK(accepted > 0);  // changed samples
    for (int i = 0; i < 20000; i++) {
        Bytes data(generator() % 200);
        for (unsigned char &b : data) b = static_cast<unsigned char>(generator());
        if (data.size() >= 8 && i % 2) std::memcpy(data.data(), good.data(), 8);
        CHECK(!vspk::decode_hrtf(data.data(), data.size(), &error));
    }
}

void slow_writer() {
    int ends[2];
    CHECK(pipe(ends) == 0);
    const Bytes good = vspk::encode_hrtf(example());
    CHECK(write(ends[1], good.data(), 100) == 100);
    std::string error;
    const std::uint64_t start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    CHECK(!vspk::read_hrtf(ends[0], 0.3, &error));
    const double seconds = static_cast<double>(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - start) / 1e9;
    CHECK(seconds > 0.25 && seconds < 5);
    CHECK(!error.empty());
    close(ends[0]);
    close(ends[1]);
    CHECK(!vspk::read_hrtf_file("/nonexistent", &error));
    CHECK(!vspk::read_hrtf_file("/dev/null", &error));
}

}  // namespace

int main() {
    signal(SIGPIPE, SIG_IGN);
    round_trip();
    refused();
    damaged();
    slow_writer();
    puts("ok");
    return 0;
}
