// SPDX-License-Identifier: BSL-1.0
#include "offline.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>
#include <utility>

namespace vspk {
namespace {

constexpr double kPi = std::numbers::pi;

// In place, forward without scaling.
void fft(Spectrum &x) {
    const std::size_t n = x.size();
    for (std::size_t i = 1, j = 0; i < n; i++) {
        std::size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(x[i], x[j]);
    }
    // Kept for the next one, usually of the same size. Goes with its thread, which nobody else looks into.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wexit-time-destructors"
    thread_local Spectrum factors;
#pragma clang diagnostic pop
    if (factors.size() != n / 2) {
        factors.resize(n / 2);
        for (std::size_t i = 0; i < n / 2; i++)
            factors[i] = std::polar(1.0, -2 * kPi * static_cast<double>(i) / static_cast<double>(n));
    }
    for (std::size_t half = 1; half < n; half *= 2) {
        const std::size_t stride = n / (2 * half);
        for (std::size_t start = 0; start < n; start += 2 * half) {
            for (std::size_t i = 0; i < half; i++) {
                const std::complex<double> a = x[start + i], w = factors[i * stride],
                                           b = x[start + i + half];
                // Written out: the operator checks for infinities.
                const std::complex<double> t(b.real() * w.real() - b.imag() * w.imag(),
                                             b.real() * w.imag() + b.imag() * w.real());
                x[start + i] = a + t;
                x[start + i + half] = a - t;
            }
        }
    }
}

double bessel_i0(double x) {
    double sum = 1, term = 1;
    for (int k = 1; k < 50 && term > 1e-14 * sum; k++) {
        term *= (x / (2 * k)) * (x / (2 * k));
        sum += term;
    }
    return sum;
}

}  // namespace

Spectrum transform(const Signal &x, std::size_t size) {
    Spectrum spectrum(size);
    std::copy(x.begin(), x.end(), spectrum.begin());
    fft(spectrum);
    return spectrum;
}

Signal inverse_transform(Spectrum spectrum) {
    for (auto &v : spectrum) v = std::conj(v);
    fft(spectrum);
    Signal x(spectrum.size());
    const double scale = 1.0 / static_cast<double>(spectrum.size());
    for (std::size_t i = 0; i < x.size(); i++) x[i] = spectrum[i].real() * scale;
    return x;
}

Signal convolve(const Signal &a, const Signal &b) {
    if (a.empty() || b.empty()) return {};
    const std::size_t count = a.size() + b.size() - 1;
    Spectrum product = transform(a, std::bit_ceil(count));
    const Spectrum other = transform(b, product.size());
    for (std::size_t i = 0; i < product.size(); i++) product[i] *= other[i];
    Signal result = inverse_transform(std::move(product));
    result.resize(count);
    return result;
}

Signal minimum_phase(const std::vector<double> &magnitude, std::size_t taps) {
    const std::size_t n = magnitude.size();
    Spectrum spectrum(n);
    for (std::size_t i = 0; i < n; i++) spectrum[i] = std::log(std::max(magnitude[i], 1e-9));
    Signal cepstrum = inverse_transform(std::move(spectrum));
    for (std::size_t i = 1; i < n / 2; i++) cepstrum[i] *= 2;
    std::fill(cepstrum.begin() + static_cast<std::ptrdiff_t>(n / 2 + 1), cepstrum.end(), 0.0);
    spectrum = transform(cepstrum, n);
    for (auto &v : spectrum) v = std::exp(v);
    Signal result = inverse_transform(std::move(spectrum));
    result.resize(std::min(taps, n));
    const std::size_t fade = result.size() / 4;
    for (std::size_t i = 0; i < fade; i++)
        result[result.size() - 1 - i] *=
            0.5 - 0.5 * std::cos(kPi * (static_cast<double>(i) + 0.5) / static_cast<double>(fade));
    return result;
}

Signal sample_at(const Signal &x, double start, double step, std::size_t count) {
    // A sinc with 32 zero crossings on each side in a Kaiser window: 90 dB of attenuation.
    constexpr double kBeta = 9, kCrossings = 32;
    static const double kNorm = bessel_i0(kBeta);
    const double cutoff = step > 1.0001 ? 0.96 / step : 1;
    const double reach = kCrossings / cutoff;
    // The weights depend only on the fraction of the position, which repeats: for 48 to 44.1 kHz
    // after 147 samples.
    std::size_t period = 1;
    while (period < 1000) {
        const double shift = static_cast<double>(period) * step;
        if (std::fabs(shift - std::round(shift)) < 1e-9) break;
        period++;
    }
    const auto taps = static_cast<std::ptrdiff_t>(2 * std::ceil(reach) + 1);
    std::vector<Signal> weights(std::min(period, count));
    Signal y(count);
    for (std::size_t n = 0; n < count; n++) {
        const double position = start + static_cast<double>(n) * step;
        double whole = std::floor(position);
        double fraction = position - whole;
        if (fraction > 1 - 1e-9) whole += 1;
        if (fraction < 1e-9 || fraction > 1 - 1e-9) fraction = 0;
        Signal &w = weights[n % period];
        if (w.empty() || period == 1000) {
            w.assign(static_cast<std::size_t>(taps), 0.0);
            for (std::ptrdiff_t i = 0; i < taps; i++) {
                const double distance = fraction + std::ceil(reach) - static_cast<double>(i);
                const double ratio = distance / reach, angle = kPi * cutoff * distance;
                if (std::fabs(ratio) >= 1) continue;
                const bool exact = cutoff == 1 && fraction == 0;
                const double sinc = std::fabs(angle) < 1e-9 ? 1 : exact ? 0 : std::sin(angle) / angle;
                w[static_cast<std::size_t>(i)] =
                    sinc * cutoff * bessel_i0(kBeta * std::sqrt(1 - ratio * ratio)) / kNorm;
            }
        }
        const auto first = static_cast<std::ptrdiff_t>(whole - std::ceil(reach));
        const std::ptrdiff_t from = std::max<std::ptrdiff_t>(0, -first),
                             to = std::min(taps, static_cast<std::ptrdiff_t>(x.size()) - first);
        double sum = 0;
        for (std::ptrdiff_t i = from; i < to; i++)
            sum += w[static_cast<std::size_t>(i)] * x[static_cast<std::size_t>(first + i)];
        y[n] = sum;
    }
    return y;
}

double loudness_weight(double f) {
    if (f < 20 || f > 20000) return 0;
    // The two filters of BS.1770 as analog prototypes: a high shelf of +4 dB and a high pass.
    const std::complex<double> s(0, f / 1681.97);
    constexpr double kShelf = 1.58486, kShelfMiddle = 1.25872, kQ = 0.70718;
    const auto shelf = (1.0 + kShelfMiddle * s / kQ + kShelf * s * s) / (1.0 + s / kQ + s * s);
    const std::complex<double> t(0, f / 38.1355);
    const auto pass = t * t / (1.0 + t / 0.50033 + t * t);
    return std::norm(shelf * pass) / f;
}

double weighted_power(const Signal &response, double rate) {
    const std::size_t size = std::bit_ceil(std::max<std::size_t>(response.size(), 8192));
    const Spectrum spectrum = transform(response, size);
    double sum = 0, total = 0;
    for (std::size_t i = 1; i <= size / 2; i++) {
        const double weight = loudness_weight(static_cast<double>(i) * rate / static_cast<double>(size));
        sum += weight * std::norm(spectrum[i]);
        total += weight;
    }
    return total > 0 ? sum / total : 0;
}

}  // namespace vspk
