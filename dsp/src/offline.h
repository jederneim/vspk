// SPDX-License-Identifier: BSL-1.0
//
// Signal processing for the IR builder, in double precision and without a hurry. Nothing here is
// for the render thread.
#pragma once

#include <complex>
#include <cstddef>
#include <vector>

namespace vspk {

using Signal = std::vector<double>;
using Spectrum = std::vector<std::complex<double>>;

// The spectrum of x, continued with zeros, at 0 .. size - 1. size: a power of two >= x.size().
Spectrum transform(const Signal &x, std::size_t size);
// Back to a real signal; the spectrum has to belong to one.
Signal inverse_transform(Spectrum spectrum);

Signal convolve(const Signal &a, const Signal &b);

// The minimum-phase response with this magnitude at 0 .. magnitude.size() - 1 (a power of two, both
// halves), cut to `taps` with a short fade.
Signal minimum_phase(const std::vector<double> &magnitude, std::size_t taps);

// x at start, start + step, ... (in samples of x), band-limited; 0 outside x. With step > 1 what
// would be aliased is removed. Exact where the position is a whole number and step is 1.
Signal sample_at(const Signal &x, double start, double step, std::size_t count);

// The weight of a frequency in loudness: K-weighting (ITU-R BS.1770) of a pink spectrum, per Hz, not
// normalized; 0 outside 20 Hz to 20 kHz.
double loudness_weight(double frequency);

// The power of a response, averaged over frequencies with loudness_weight(). A plain gain g gives g^2.
double weighted_power(const Signal &response, double rate);

}  // namespace vspk
