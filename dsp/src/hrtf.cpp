// SPDX-License-Identifier: BSL-1.0
#include "hrtf.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <bit>
#include <climits>
#include <cmath>
#include <cstring>

namespace vspk {
namespace {

static_assert(std::endian::native == std::endian::little);
static_assert(sizeof(Direction) == 2 * sizeof(float));

struct Header {
    char magic[8];
    std::uint32_t version, kind, rate, directions, taps, zero;
};
static_assert(sizeof(Header) == kHrtfHeaderSize);

constexpr char kMagic[] = "VSPKHRTF";

std::string problem(std::uint32_t kind, std::uint32_t rate, std::uint64_t directions,
                    std::uint32_t taps) {
    const std::uint32_t most =
        kind == static_cast<std::uint32_t>(Hrtf::Kind::kRoom) ? kHrtfMaxRoomTaps : kHrtfMaxTaps;
    if (kind > static_cast<std::uint32_t>(Hrtf::Kind::kRoom)) return "unknown kind";
    if (rate < kHrtfMinRate || rate > kHrtfMaxRate) return "unusable rate";
    if (directions == 0) return "no directions";
    if (directions > kHrtfMaxDirections) return "too many directions";
    if (taps < kHrtfMinTaps) return "responses too short";
    if (taps > most) return "responses too long";
    if (directions * kEars * taps > kHrtfMaxSamples) return "too much data";
    return "";
}

std::string problem(const Header &header) {
    if (std::memcmp(header.magic, kMagic, sizeof header.magic) != 0) return "not an HRTF file";
    if (header.version != kHrtfVersion) return "unknown version";
    if (header.zero != 0) return "damaged header";
    return problem(header.kind, header.rate, header.directions, header.taps);
}

std::size_t direction_bytes(const Header &header) { return header.directions * sizeof(Direction); }
std::size_t sample_bytes(const Header &header) {
    return std::size_t{header.directions} * kEars * header.taps * sizeof(float);
}

std::string content_problem(const Hrtf &hrtf) {
    for (const Direction &d : hrtf.directions)
        if (!(d.azimuth >= 0 && d.azimuth < 360 && d.elevation >= -90 && d.elevation <= 90))
            return "invalid direction";
    float largest = 0;
    for (const float x : hrtf.samples) {
        const float size = std::fabs(x);
        if (!(size <= kHrtfMaxSample)) return "invalid sample";
        largest = std::max(largest, size);
    }
    if (largest < 1e-6f) return "silent responses";
    return "";
}

Hrtf sized(const Header &header) {
    Hrtf hrtf;
    hrtf.kind = static_cast<Hrtf::Kind>(header.kind);
    hrtf.rate = header.rate;
    hrtf.taps = header.taps;
    hrtf.directions.resize(header.directions);
    hrtf.samples.resize(sample_bytes(header) / sizeof(float));
    return hrtf;
}

std::nullopt_t fail(std::string *error, const std::string &why) {
    *error = why;
    return std::nullopt;
}

std::uint64_t now() { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }

// Reads until size bytes are there; short if the file ends, -1 on an error or after `end`.
ssize_t read_all(int descriptor, void *out, std::size_t size, std::uint64_t end) {
    std::size_t done = 0;
    while (done < size) {
        if (end != 0) {
            const std::uint64_t time = now();
            if (time >= end) {
                errno = ETIMEDOUT;
                return -1;
            }
            pollfd wanted = {.fd = descriptor, .events = POLLIN, .revents = 0};
            const std::uint64_t left = std::min<std::uint64_t>((end - time) / 1000000 + 1, INT_MAX);
            const int ready = poll(&wanted, 1, static_cast<int>(left));
            if (ready < 0 && errno != EINTR) return -1;
            if (ready <= 0) continue;
        }
        const ssize_t got = read(descriptor, static_cast<char *>(out) + done, size - done);
        if (got < 0 && errno == EINTR) continue;
        if (got < 0) return -1;
        if (got == 0) break;
        done += static_cast<std::size_t>(got);
    }
    return static_cast<ssize_t>(done);
}

}  // namespace

std::string hrtf_problem(const Hrtf &hrtf) {
    const std::string why = problem(static_cast<std::uint32_t>(hrtf.kind), hrtf.rate,
                                    hrtf.directions.size(), hrtf.taps);
    if (!why.empty()) return why;
    if (hrtf.samples.size() != hrtf.directions.size() * kEars * hrtf.taps) return "wrong size";
    return content_problem(hrtf);
}

std::vector<unsigned char> encode_hrtf(const Hrtf &hrtf) {
    Header header = {};
    std::memcpy(header.magic, kMagic, sizeof header.magic);
    header.version = kHrtfVersion;
    header.kind = static_cast<std::uint32_t>(hrtf.kind);
    header.rate = hrtf.rate;
    header.directions = static_cast<std::uint32_t>(hrtf.directions.size());
    header.taps = hrtf.taps;
    std::vector<unsigned char> data(sizeof header + direction_bytes(header) + sample_bytes(header));
    std::memcpy(data.data(), &header, sizeof header);
    std::memcpy(data.data() + sizeof header, hrtf.directions.data(), direction_bytes(header));
    std::memcpy(data.data() + sizeof header + direction_bytes(header), hrtf.samples.data(),
                sample_bytes(header));
    return data;
}

std::optional<Hrtf> decode_hrtf(const unsigned char *data, std::size_t size, std::string *error) {
    Header header;
    if (size < sizeof header) return fail(error, "not an HRTF file");
    std::memcpy(&header, data, sizeof header);
    const std::string why = problem(header);
    if (!why.empty()) return fail(error, why);
    if (size != sizeof header + direction_bytes(header) + sample_bytes(header))
        return fail(error, "wrong size");
    Hrtf hrtf = sized(header);
    std::memcpy(hrtf.directions.data(), data + sizeof header, direction_bytes(header));
    std::memcpy(hrtf.samples.data(), data + sizeof header + direction_bytes(header),
                sample_bytes(header));
    const std::string bad = content_problem(hrtf);
    if (!bad.empty()) return fail(error, bad);
    return hrtf;
}

std::optional<Hrtf> read_hrtf(int descriptor, double seconds, std::string *error) {
    const std::uint64_t end = seconds > 0 ? now() + static_cast<std::uint64_t>(seconds * 1e9) : 0;
    const auto failed = [error](ssize_t got) {
        return fail(error, got < 0 ? std::strerror(errno) : "file too short");
    };
    Header header;
    ssize_t got = read_all(descriptor, &header, sizeof header, end);
    if (got != static_cast<ssize_t>(sizeof header)) return failed(got);
    const std::string why = problem(header);
    if (!why.empty()) return fail(error, why);
    Hrtf hrtf = sized(header);
    got = read_all(descriptor, hrtf.directions.data(), direction_bytes(header), end);
    if (got != static_cast<ssize_t>(direction_bytes(header))) return failed(got);
    got = read_all(descriptor, hrtf.samples.data(), sample_bytes(header), end);
    if (got != static_cast<ssize_t>(sample_bytes(header))) return failed(got);
    char more = 0;
    got = read_all(descriptor, &more, 1, end);
    if (got < 0) return failed(got);
    if (got > 0) return fail(error, "wrong size");
    const std::string bad = content_problem(hrtf);
    if (!bad.empty()) return fail(error, bad);
    return hrtf;
}

std::optional<Hrtf> read_hrtf_file(const std::string &path, std::string *error) {
    // Not blocking, in case it is a pipe that nobody writes to.
    const int descriptor = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (descriptor < 0) return fail(error, std::strerror(errno));
    std::optional<Hrtf> hrtf = read_hrtf(descriptor, 0, error);
    close(descriptor);
    return hrtf;
}

}  // namespace vspk
