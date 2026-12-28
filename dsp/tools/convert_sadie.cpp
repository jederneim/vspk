// SPDX-License-Identifier: BSL-1.0
//
// Makes the files in dsp/data from the SADIE II database (dsp/data/README.md):
//
//   vspk-convert-sadie VSPK IN.sofa OUT.vhrtf
//
// VSPK is the built `vspk`, whose import process reads the SOFA file. Only a part of the measured
// directions is kept, with unchanged samples: the horizontal plane every 5 degrees; elevations of 15,
// 30, 45, 60 and 75 degrees above and below every 15 degrees; straight up and down.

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

}  // namespace

int main(int argc, char **argv) {
    if (argc != 4) {
        std::fprintf(stderr, "usage: %s VSPK IN.sofa OUT.vhrtf\n", argv[0]);
        return 2;
    }
    const int file = open(argv[2], O_RDONLY | O_CLOEXEC);
    if (file < 0) {
        std::perror(argv[2]);
        return 1;
    }
    std::string error;
    const auto all = vspk::import_hrtf(argv[1], file, &error);
    close(file);
    if (!all) {
        std::fprintf(stderr, "%s: %s\n", argv[2], error.c_str());
        return 1;
    }

    vspk::Hrtf part;
    part.rate = all->rate;
    part.taps = all->taps;
    bool complete = true;
    for (int a = 0; a < 360; a += 5) complete &= keep(&part, static_cast<float>(a), 0, *all);
    for (int e = 15; e < 90; e += 15)
        for (const int side : {e, -e})
            for (int a = 0; a < 360; a += 15)
                complete &= keep(&part, static_cast<float>(a), static_cast<float>(side), *all);
    complete &= keep(&part, 0, 90, *all);
    complete &= keep(&part, 0, -90, *all);
    if (!complete) return 1;
    error = vspk::hrtf_problem(part);
    if (!error.empty()) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }
    const auto data = vspk::encode_hrtf(part);
    std::FILE *out = std::fopen(argv[3], "wb");
    const bool written = out && std::fwrite(data.data(), data.size(), 1, out) == 1;
    if (!out || std::fclose(out) != 0 || !written) {
        std::perror(argv[3]);
        return 1;
    }
    std::printf("%s: %zu directions, %u samples at %u Hz, %zu bytes\n", argv[3],
                part.directions.size(), part.taps, part.rate, data.size());
    return 0;
}
