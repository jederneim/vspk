// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <array>
#include <vector>

#include "hrtf.h"
#include "render_settings.h"
#include "offline.h"

namespace vspk {

using EarSignals = std::array<Signal, kEars>;

// The angle between two directions, in degrees.
double angle_between(const Direction &a, const Direction &b);

// The first sample that reaches half the larger peak of both ears. A lower threshold would find the
// ringing that filters of the measurement leave before the sound: in SADIE II a tenth of the peak,
// up to 0.4 ms early.
std::size_t onset(const EarSignals &h);

// Free-field responses, equalized for the diffuse field, for any direction. Part of the IR builder.
class Head {
public:
    // hrtf: checked (hrtf_problem) and free-field; has to outlive this.
    Head(const Hrtf &hrtf, const RenderSettings &settings);

    double rate() const { return rate_; }
    std::size_t nearest(const Direction &direction) const;
    EarSignals measured(std::size_t index) const;
    // Interpolated between up to three measured directions around it. The parts are aligned in time
    // first, else the high frequencies would cancel out.
    EarSignals toward(const Direction &direction) const;

    const Signal &equalizer() const { return equalizer_; }
    // Of all directions together and equalized, at 0 .. size() - 1 of a transform: the mean power, and
    // the correlation between the ears.
    const std::vector<double> &diffuse_power() const { return diffuse_power_; }
    const std::vector<double> &ear_correlation() const { return ear_correlation_; }

private:
    EarSignals raw(std::size_t index) const;
    void analyze(const RenderSettings &settings);

    const Hrtf &hrtf_;
    double rate_;
    std::size_t first_ = 0;  // the part of the responses that is used
    std::size_t taps_ = 0;
    Signal equalizer_;
    std::vector<double> diffuse_power_;
    std::vector<double> ear_correlation_;
};

}  // namespace vspk
