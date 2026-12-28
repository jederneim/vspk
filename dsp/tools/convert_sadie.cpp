// SPDX-License-Identifier: BSL-1.0
//
// Makes the files in dsp/data from the SADIE II database (dsp/data/README.md):
//
//   vspk-convert-sadie VSPK hrir IN.sofa OUT.vhrtf
//   vspk-convert-sadie VSPK brir IN.sofa OUT.vhrtf
//
// VSPK is the built `vspk`, whose import process reads the SOFA file. Only a part of the measured
// directions is kept, with unchanged samples:
//
//   hrir  the horizontal plane every 5 degrees; elevations of 15, 30, 45, 60 and 75 degrees above
//         and below every 15 degrees; straight up and down
//   brir  the horizontal plane every 45 degrees, without the zeros at the end

#include <fcntl.h>
#include <unistd.h>

#include <cmath>
#include <cstdio>
#include <string>

#include "head.h"
#include "import_process.h"

namespace {

bool keep(vspk::Hrtf *hrtf, float azimuth, float elevation, const vspk::Hrtf &from) {
    for (std::size_t i = 0; i < from.directions.size(); i++) {
        if (vspk::angle_between({azimuth, elevation}, from.directions[i]) > 0.06) continue;
        hrtf->directions.push_back(from.directions[i]);
        hrtf->samples.insert(hrtf->samples.end(), from.response(i, 0),
                             from.response(i, 0) + vspk::kEars * from.taps);
        return true;
    }
    std::fprintf(stderr, "no response for %g, %g\n", static_cast<double>(azimuth),
                 static_cast<double>(elevation));
    return false;
}

void remove_zeros_at_end(vspk::Hrtf *hrtf) {
    std::uint32_t length = 0;
    const std::size_t responses = hrtf->directions.size() * vspk::kEars;
    for (std::size_t r = 0; r < responses; r++)
        for (std::uint32_t i = length; i < hrtf->taps; i++)
            if (hrtf->samples[r * hrtf->taps + i] != 0) length = i + 1;
    std::vector<float> samples;
    for (std::size_t r = 0; r < responses; r++) {
        const auto start = hrtf->samples.begin() + static_cast<std::ptrdiff_t>(r * hrtf->taps);
        samples.insert(samples.end(), start, start + length);
    }
    hrtf->samples = samples;
    hrtf->taps = length;
}

}  // namespace

int main(int argc, char **argv) {
    const std::string what = argc == 5 ? argv[2] : "";
    if (what != "hrir" && what != "brir") {
        std::fprintf(stderr, "usage: %s VSPK hrir|brir IN.sofa OUT.vhrtf\n", argv[0]);
        return 2;
    }
    const auto kind = what == "hrir" ? vspk::Hrtf::Kind::kFreeField : vspk::Hrtf::Kind::kRoom;
    const int file = open(argv[3], O_RDONLY | O_CLOEXEC);
    if (file < 0) {
        std::perror(argv[3]);
        return 1;
    }
    std::string error;
    const auto all = vspk::import_hrtf(argv[1], file, &error, vspk::kImportSeconds, kind);
    close(file);
    if (!all) {
        std::fprintf(stderr, "%s: %s\n", argv[3], error.c_str());
        return 1;
    }

    vspk::Hrtf part;
    part.kind = kind;
    part.rate = all->rate;
    part.taps = all->taps;
    bool complete = true;
    const int step = kind == vspk::Hrtf::Kind::kRoom ? 45 : 5;
    for (int a = 0; a < 360; a += step) complete &= keep(&part, static_cast<float>(a), 0, *all);
    if (kind == vspk::Hrtf::Kind::kFreeField) {
        for (int e = 15; e < 90; e += 15)
            for (const int side : {e, -e})
                for (int a = 0; a < 360; a += 15)
                    complete &= keep(&part, static_cast<float>(a), static_cast<float>(side), *all);
        complete &= keep(&part, 0, 90, *all);
        complete &= keep(&part, 0, -90, *all);
    }
    if (!complete) return 1;
    remove_zeros_at_end(&part);
    error = vspk::hrtf_problem(part);
    if (!error.empty()) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }
    const auto data = vspk::encode_hrtf(part);
    std::FILE *out = std::fopen(argv[4], "wb");
    const bool written = out && std::fwrite(data.data(), data.size(), 1, out) == 1;
    if (!out || std::fclose(out) != 0 || !written) {
        std::perror(argv[4]);
        return 1;
    }
    std::printf("%s: %zu directions, %u samples at %u Hz, %zu bytes\n", argv[4],
                part.directions.size(), part.taps, part.rate, data.size());
    return 0;
}
