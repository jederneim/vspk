// SPDX-License-Identifier: BSL-1.0
#include "sofa.h"

#include <errno.h>
#include <sandbox.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <numbers>
#include <utility>
#include <vector>

#include "import_process.h"
#include "mysofa.h"

namespace vspk {
namespace {

std::nullopt_t fail(std::string *error, const std::string &why) {
    *error = why;
    return std::nullopt;
}

bool attribute_is(MYSOFA_ATTRIBUTE *attributes, const char *name, const char *value) {
    for (; attributes; attributes = attributes->next)
        if (attributes->name && attributes->value && std::strcmp(attributes->name, name) == 0)
            return std::strcmp(attributes->value, value) == 0;
    return false;
}

std::string convention_problem(MYSOFA_HRTF *sofa, Hrtf::Kind kind) {
    if (kind == Hrtf::Kind::kFreeField) {
        const int result = mysofa_check(sofa);
        if (result == MYSOFA_OK) return "";
        if (!attribute_is(sofa->attributes, "SOFAConventions", "SimpleFreeFieldHRIR"))
            return "the file does not contain free-field HRIRs (SimpleFreeFieldHRIR)";
        return "unsupported SOFA file (" + std::to_string(result) + ")";
    }
    if (!attribute_is(sofa->attributes, "SOFAConventions", "SingleRoomSRIR") &&
        !attribute_is(sofa->attributes, "SOFAConventions", "MultiSpeakerBRIR"))
        return "the file does not contain room responses";
    if (sofa->R != 2 || sofa->E != 1) return "unsupported SOFA file";
    return "";
}

// x, y, z in metres or azimuth, elevation, radius. False if it has no direction.
bool to_direction(const float *position, bool cartesian, Direction *direction, double *radius) {
    double a = static_cast<double>(position[0]), b = static_cast<double>(position[1]),
           c = static_cast<double>(position[2]);
    if (!std::isfinite(a) || !std::isfinite(b) || !std::isfinite(c)) return false;
    if (cartesian) {
        constexpr double kDegrees = 180 / std::numbers::pi;
        const double x = a, y = b, z = c;
        c = std::sqrt(x * x + y * y + z * z);
        if (!(c > 1e-6)) return false;
        a = std::atan2(y, x) * kDegrees;
        b = std::atan2(z, std::hypot(x, y)) * kDegrees;
    }
    if (std::fabs(a) > 720 || std::fabs(b) > 90.001) return false;
    a = std::fmod(a + 720, 360);
    direction->azimuth = static_cast<float>(a);
    if (direction->azimuth >= 360) direction->azimuth = 0;
    direction->elevation = static_cast<float>(std::clamp(b, -90., 90.));
    *radius = c;
    return true;
}

}  // namespace

std::optional<Hrtf> read_sofa(const char *data, std::size_t size, Hrtf::Kind kind,
                              std::string *error) {
    int result = 0;
    const std::unique_ptr<MYSOFA_HRTF, decltype(&mysofa_free)> sofa(
        mysofa_load_data(data, size, &result), mysofa_free);
    if (!sofa) return fail(error, "not a readable SOFA file (" + std::to_string(result) + ")");
    const std::string why = convention_problem(sofa.get(), kind);
    if (!why.empty()) return fail(error, why);

    // The library does not compare the sizes with the dimensions.
    const std::uint64_t count = sofa->M, taps = sofa->N;
    if (count == 0 || taps == 0 || count * taps > kHrtfMaxSamples)
        return fail(error, "too much or no data");
    if (!sofa->DataIR.values || sofa->DataIR.elements != count * kEars * taps ||
        !sofa->SourcePosition.values || sofa->SourcePosition.elements != count * 3 ||
        !sofa->DataSamplingRate.values || sofa->DataSamplingRate.elements < 1)
        return fail(error, "the file's dimensions do not match its data");
    const float rate = sofa->DataSamplingRate.values[0];
    if (!(rate >= static_cast<float>(kHrtfMinRate) && rate <= static_cast<float>(kHrtfMaxRate)))
        return fail(error, "unusable rate");
    const bool cartesian = attribute_is(sofa->SourcePosition.attributes, "Type", "cartesian");
    if (!cartesian && !attribute_is(sofa->SourcePosition.attributes, "Type", "spherical"))
        return fail(error, "unknown coordinates");

    // Of several distances in one direction the farthest is used.
    std::map<std::pair<long, long>, std::pair<std::size_t, double>> chosen;
    std::vector<Direction> directions(count);
    for (std::size_t m = 0; m < count; m++) {
        double radius = 0;
        if (!to_direction(sofa->SourcePosition.values + m * 3, cartesian, &directions[m], &radius))
            return fail(error, "invalid direction");
        const std::pair<long, long> key = {std::lround(directions[m].azimuth * 50) % 18000,
                                           std::lround(directions[m].elevation * 50)};
        const auto [at, added] = chosen.try_emplace(key, m, radius);
        if (!added && radius > at->second.second * 1.001) at->second = {m, radius};
    }

    // Delays that are not part of the responses. One value per ear, or per direction and ear.
    const MYSOFA_ARRAY &delays = sofa->DataDelay;
    std::vector<double> delay(count * kEars, 0.0);
    if (delays.values && delays.elements != 0) {
        if (delays.elements != kEars && delays.elements != count * kEars)
            return fail(error, "the file's dimensions do not match its delays");
        for (std::size_t i = 0; i < delay.size(); i++) {
            delay[i] = static_cast<double>(delays.values[i % delays.elements]);
            if (!(std::fabs(delay[i]) <= kHrtfMaxTaps)) return fail(error, "invalid delay");
        }
    }
    const auto [least, most] = std::minmax_element(delay.begin(), delay.end());
    const double first = *least;
    const std::uint64_t length = taps + static_cast<std::uint64_t>(std::lround(*most - first));

    Hrtf hrtf;
    hrtf.kind = kind;
    hrtf.rate = static_cast<std::uint32_t>(std::lround(rate));
    const std::uint32_t longest = kind == Hrtf::Kind::kRoom ? kHrtfMaxRoomTaps : kHrtfMaxTaps;
    if (length > longest) return fail(error, "responses too long");
    if (chosen.size() * kEars * length > kHrtfMaxSamples) return fail(error, "too much data");
    hrtf.taps = static_cast<std::uint32_t>(std::max<std::uint64_t>(length, kHrtfMinTaps));
    std::vector<std::size_t> kept;
    for (const auto &[key, value] : chosen) kept.push_back(value.first);
    std::sort(kept.begin(), kept.end());
    hrtf.samples.assign(kept.size() * kEars * hrtf.taps, 0.0f);
    for (const std::size_t m : kept) {
        for (std::size_t ear = 0; ear < kEars; ear++) {
            const float *from = sofa->DataIR.values + (m * kEars + ear) * taps;
            const long shift = std::lround(delay[m * kEars + ear] - first);
            std::copy(from, from + taps, hrtf.response(hrtf.directions.size(), ear) + shift);
        }
        hrtf.directions.push_back(directions[m]);
    }
    const std::string bad = hrtf_problem(hrtf);
    if (!bad.empty()) return fail(error, bad);
    return hrtf;
}

bool enter_sandbox() {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"  // since 10.8, without a successor
    char *message = nullptr;
    const int result = sandbox_init("(version 1)(deny default)", 0, &message);
    if (result != 0) {
        std::fprintf(stderr, "sandbox: %s\n", message ? message : "failed");
        sandbox_free_error(message);
    }
#pragma clang diagnostic pop
    return result == 0;
}

int import_hrtf_main(Hrtf::Kind kind) {
    // The parent ends this process in time; these help if the parent is gone.
    alarm(kImportSeconds + 2);
    const rlimit none = {0, 0};
    setrlimit(RLIMIT_CORE, &none);
    if (!enter_sandbox()) return 1;

    std::vector<char> data;
    while (data.size() <= kSofaMaxBytes) {
        constexpr std::size_t kPiece = std::size_t{1} << 20;
        const std::size_t before = data.size();
        data.resize(before + kPiece);
        const ssize_t got = read(STDIN_FILENO, data.data() + before, kPiece);
        data.resize(before + static_cast<std::size_t>(std::max<ssize_t>(got, 0)));
        if (got < 0 && errno == EINTR) continue;
        if (got < 0) {
            std::fprintf(stderr, "cannot read the file: %s\n", std::strerror(errno));
            return 1;
        }
        if (got == 0) break;
    }
    if (data.size() > kSofaMaxBytes) {
        std::fprintf(stderr, "file too large\n");
        return 1;
    }
    std::string error;
    const std::optional<Hrtf> hrtf = read_sofa(data.data(), data.size(), kind, &error);
    if (!hrtf) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }
    const std::vector<unsigned char> out = encode_hrtf(*hrtf);
    for (std::size_t done = 0; done < out.size();) {
        const ssize_t written = write(STDOUT_FILENO, out.data() + done, out.size() - done);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) {
            std::fprintf(stderr, "cannot write the result: %s\n", std::strerror(errno));
            return 1;
        }
        done += static_cast<std::size_t>(written);
    }
    return 0;
}

}  // namespace vspk
