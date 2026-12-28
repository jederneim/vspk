// SPDX-License-Identifier: BSL-1.0
#include "head.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>
#include <numeric>

namespace vspk {
namespace {

constexpr double kRadians = std::numbers::pi / 180;
using Vector = std::array<double, 3>;

Vector vector_of(const Direction &d) {
    const double a = static_cast<double>(d.azimuth) * kRadians,
                 e = static_cast<double>(d.elevation) * kRadians;
    return {std::cos(e) * std::cos(a), std::cos(e) * std::sin(a), std::sin(e)};
}

double dot(const Vector &a, const Vector &b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

double determinant(const Vector &a, const Vector &b, const Vector &c) {
    return a[0] * (b[1] * c[2] - b[2] * c[1]) - a[1] * (b[0] * c[2] - b[2] * c[0]) +
           a[2] * (b[0] * c[1] - b[1] * c[0]);
}

// How many samples later than a does b come, at most `most`? By correlation, with fractions.
double delay_between(const Signal &a, const Signal &b, int most) {
    std::vector<double> correlation(static_cast<std::size_t>(2 * most + 1));
    const int count = static_cast<int>(a.size());
    for (int lag = -most; lag <= most; lag++) {
        double sum = 0;
        for (int i = std::max(0, -lag); i < std::min(count, count - lag); i++)
            sum += a[static_cast<std::size_t>(i)] * b[static_cast<std::size_t>(i + lag)];
        correlation[static_cast<std::size_t>(lag + most)] = sum;
    }
    const auto best = static_cast<std::size_t>(
        std::max_element(correlation.begin(), correlation.end()) - correlation.begin());
    double fraction = 0;
    if (best > 0 && best + 1 < correlation.size()) {
        const double l = correlation[best - 1], m = correlation[best], r = correlation[best + 1];
        const double bend = l - 2 * m + r;
        if (bend < 0) fraction = std::clamp(0.5 * (l - r) / bend, -0.5, 0.5);
    }
    return static_cast<double>(best) - most + fraction;
}

// The mean over a band of `octaves` around each frequency, for both halves of a spectrum.
std::vector<double> smooth(const std::vector<double> &power, double octaves) {
    const std::size_t n = power.size(), half = n / 2;
    std::vector<double> sums(half + 2);
    for (std::size_t i = 0; i <= half; i++) sums[i + 1] = sums[i] + power[i];
    const double ratio = std::exp2(octaves / 2);
    std::vector<double> result(n);
    for (std::size_t i = 0; i <= half; i++) {
        const auto low = static_cast<std::size_t>(std::floor(static_cast<double>(i) / ratio + 0.5));
        const std::size_t high = std::min(
            half, static_cast<std::size_t>(std::floor(static_cast<double>(i) * ratio + 0.5)));
        result[i] = (sums[high + 1] - sums[low]) / static_cast<double>(high + 1 - low);
        if (i > 0 && i < half) result[n - i] = result[i];
    }
    return result;
}

}  // namespace

double angle_between(const Direction &a, const Direction &b) {
    return std::acos(std::clamp(dot(vector_of(a), vector_of(b)), -1.0, 1.0)) / kRadians;
}

std::size_t onset(const EarSignals &h) {
    double peak = 0;
    for (const Signal &ear : h)
        for (const double x : ear) peak = std::max(peak, std::fabs(x));
    std::size_t first = std::max(h[0].size(), h[1].size());
    for (const Signal &ear : h)
        for (std::size_t i = 0; i < std::min(first, ear.size()); i++)
            if (std::fabs(ear[i]) >= 0.5 * peak) {
                first = i;
                break;
            }
    return first;
}

Head::Head(const Hrtf &hrtf, const RenderSettings &settings)
    : hrtf_(hrtf), rate_(hrtf.rate), taps_(hrtf.taps) {
    // 20 ms are more than any head needs. Longer responses only cost time.
    const auto longest = static_cast<std::size_t>(0.02 * rate_);
    if (taps_ > longest) {
        std::size_t earliest = taps_;
        for (std::size_t i = 0; i < hrtf_.directions.size(); i++) {
            const float *ears = hrtf_.response(i, 0);
            const EarSignals h = {Signal(ears, ears + hrtf_.taps),
                                  Signal(ears + hrtf_.taps, ears + 2 * hrtf_.taps)};
            earliest = std::min(earliest, onset(h));
        }
        const auto before = static_cast<std::size_t>(0.001 * rate_);
        first_ = std::min(earliest > before ? earliest - before : 0, taps_ - longest);
        taps_ = longest;
    }
    analyze(settings);
}

EarSignals Head::raw(std::size_t index) const {
    EarSignals h;
    for (std::size_t ear = 0; ear < kEars; ear++) {
        const float *from = hrtf_.response(index, ear) + first_;
        h[ear].assign(from, from + taps_);
        // A cut end would click.
        const std::size_t fade = std::min<std::size_t>(taps_ / 8, 32);
        for (std::size_t i = 0; i < fade; i++)
            h[ear][taps_ - 1 - i] *= static_cast<double>(i) / static_cast<double>(fade);
    }
    return h;
}

std::size_t Head::nearest(const Direction &direction) const {
    const Vector wanted = vector_of(direction);
    std::size_t best = 0;
    double closest = -2;
    for (std::size_t i = 0; i < hrtf_.directions.size(); i++) {
        const double c = dot(wanted, vector_of(hrtf_.directions[i]));
        if (c > closest) {
            closest = c;
            best = i;
        }
    }
    return best;
}

void Head::analyze(const RenderSettings &settings) {
    // Points spread evenly over the sphere, each standing for the nearest measured direction, give
    // every direction the weight of the area around it.
    constexpr int kPoints = 1000;
    std::vector<int> weights(hrtf_.directions.size());
    for (int i = 0; i < kPoints; i++) {
        const double z = 1 - (2 * i + 1) / double{kPoints};
        const double turn = std::fmod(i * 137.50776405, 360);
        weights[nearest({static_cast<float>(turn), static_cast<float>(std::asin(z) / kRadians)})]++;
    }
    const std::size_t size = std::bit_ceil(std::max<std::size_t>(4 * taps_, 4096));
    std::vector<double> power(size), left(size), right(size), cross(size);
    for (std::size_t d = 0; d < weights.size(); d++) {
        if (weights[d] == 0) continue;
        const EarSignals h = raw(d);
        const Spectrum l = transform(h[0], size), r = transform(h[1], size);
        const double weight = weights[d] / double{kPoints};
        for (std::size_t i = 0; i < size; i++) {
            left[i] += weight * std::norm(l[i]);
            right[i] += weight * std::norm(r[i]);
            cross[i] += weight * (l[i].real() * r[i].real() + l[i].imag() * r[i].imag());
        }
    }
    for (std::size_t i = 0; i < size; i++) power[i] = (left[i] + right[i]) / 2;
    power = smooth(power, settings.eq_smoothing);
    left = smooth(left, settings.eq_smoothing);
    right = smooth(right, settings.eq_smoothing);
    cross = smooth(cross, settings.eq_smoothing);
    ear_correlation_.resize(size);
    for (std::size_t i = 0; i < size; i++)
        ear_correlation_[i] =
            std::clamp(cross[i] / std::sqrt(std::max(left[i] * right[i], 1e-300)), -1.0, 1.0);

    // Relative to the middle of the spectrum, and with nothing special where the measurement has no
    // meaning: below 60 Hz and above 18 kHz.
    const auto bin = [&](double f) {
        const auto i = static_cast<std::size_t>(std::lround(f / rate_ * static_cast<double>(size)));
        return std::min(i, size / 2);
    };
    double middle = 0;
    for (std::size_t i = bin(300); i <= bin(3000); i++) middle += std::log(std::max(power[i], 1e-300));
    middle /= static_cast<double>(bin(3000) - bin(300) + 1);
    const double limit = settings.eq_limit_db / 20 * std::numbers::ln10;
    std::vector<double> magnitude(size);
    for (std::size_t i = 0; i <= size / 2; i++) {
        const std::size_t from = std::clamp(i, bin(60), bin(18000));
        const double wanted = 0.5 * (middle - std::log(std::max(power[from], 1e-300)));
        magnitude[i] = std::exp(settings.eq_amount * std::clamp(wanted, -limit, limit));
        if (i > 0 && i < size / 2) magnitude[size - i] = magnitude[i];
    }
    equalizer_ = minimum_phase(magnitude, static_cast<std::size_t>(0.01 * rate_));
    diffuse_power_.resize(size);
    for (std::size_t i = 0; i < size; i++) diffuse_power_[i] = power[i] * magnitude[i] * magnitude[i];
}

EarSignals Head::measured(std::size_t index) const {
    EarSignals h = raw(index);
    for (Signal &ear : h) ear = convolve(ear, equalizer_);
    return h;
}

EarSignals Head::toward(const Direction &direction) const {
    const std::size_t closest = nearest(direction);
    if (angle_between(direction, hrtf_.directions[closest]) < 0.5) return measured(closest);

    // The smallest triangle of measured directions around it, among the nearest ones. On a line
    // between two of them the third gets the weight 0.
    constexpr std::size_t kCandidates = 24;
    const Vector wanted = vector_of(direction);
    std::vector<std::pair<double, std::size_t>> near(hrtf_.directions.size());
    for (std::size_t i = 0; i < near.size(); i++)
        near[i] = {-dot(wanted, vector_of(hrtf_.directions[i])), i};
    const std::size_t count = std::min(near.size(), kCandidates);
    std::partial_sort(near.begin(), near.begin() + static_cast<std::ptrdiff_t>(count), near.end());
    std::array<std::pair<std::size_t, double>, 3> parts = {{{closest, 1}, {closest, 0}, {closest, 0}}};
    double smallest = 1e9;
    for (std::size_t i = 0; i < count; i++) {
        for (std::size_t j = i + 1; j < count; j++) {
            for (std::size_t k = j + 1; k < count; k++) {
                const double size = -near[i].first - near[j].first - near[k].first;
                if (3 - size >= smallest) continue;
                const Vector a = vector_of(hrtf_.directions[near[i].second]),
                             b = vector_of(hrtf_.directions[near[j].second]),
                             c = vector_of(hrtf_.directions[near[k].second]);
                const double all = determinant(a, b, c);
                if (std::fabs(all) < 1e-9) continue;
                const double u = determinant(wanted, b, c) / all, v = determinant(a, wanted, c) / all,
                             w = determinant(a, b, wanted) / all;
                if (u < -1e-6 || v < -1e-6 || w < -1e-6) continue;
                smallest = 3 - size;
                const double sum = u + v + w;
                parts = {{{near[i].second, u / sum}, {near[j].second, v / sum}, {near[k].second, w / sum}}};
            }
        }
    }

    EarSignals result;
    const int most = static_cast<int>(0.0008 * rate_);
    for (std::size_t ear = 0; ear < kEars; ear++) {
        std::array<Signal, 3> h;
        std::array<double, 3> delay = {};
        double mean = 0;
        for (std::size_t p = 0; p < 3; p++) {
            if (parts[p].second < 1e-4) continue;
            h[p] = raw(parts[p].first)[ear];
            const Signal &reference = !h[0].empty() ? h[0] : !h[1].empty() ? h[1] : h[2];
            delay[p] = delay_between(reference, h[p], most);
            mean += parts[p].second * delay[p];
        }
        Signal sum(taps_);
        for (std::size_t p = 0; p < 3; p++) {
            if (h[p].empty()) continue;
            const Signal moved = sample_at(h[p], delay[p] - mean, 1, taps_);
            for (std::size_t i = 0; i < taps_; i++) sum[i] += parts[p].second * moved[i];
        }
        result[ear] = convolve(sum, equalizer_);
    }
    return result;
}

}  // namespace vspk
