// SPDX-License-Identifier: BSL-1.0
#include "ir_builder.h"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "head.h"
#include "room.h"

namespace vspk {
namespace {

// The channels in the order of the virtual device.
enum Channel : std::size_t { kL, kR, kC, kLfe, kLs, kRs, kRls, kRrs };
static_assert(kRrs + 1 == VSPK_CHANNELS);

double from_db(double db) { return std::pow(10, db / 20); }

double energy(const EarSignals &h) {
    double sum = 0;
    for (const Signal &ear : h)
        for (const double x : ear) sum += x * x;
    return sum;
}

// Linkwitz-Riley, 24 dB per octave, until it has decayed by 80 dB. Starts after `lead` zeros.
Signal low_pass(double cutoff, double rate, std::size_t lead) {
    const double w = 2 * std::numbers::pi * cutoff / rate, alpha = std::sin(w) / std::numbers::sqrt2;
    const double a0 = 1 + alpha, a1 = -2 * std::cos(w) / a0, a2 = (1 - alpha) / a0;
    const double b0 = (1 - std::cos(w)) / 2 / a0;
    Signal h(lead + static_cast<std::size_t>(rate * 4 / cutoff));
    h[lead] = 1;
    for (int pass = 0; pass < 2; pass++) {
        double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
        for (double &v : h) {
            const double y = b0 * (v + 2 * x1 + x2) - a1 * y1 - a2 * y2;
            x2 = x1;
            x1 = v;
            y2 = y1;
            y1 = y;
            v = y;
        }
    }
    return h;
}

// Cuts off an end that nobody can hear, 90 dB below the whole, with a fade of 2 ms.
void trim(Signal &h, double rate) {
    double total = 0, rest = 0;
    for (const double x : h) total += x * x;
    std::size_t length = h.size();
    while (length > 0 && (rest += h[length - 1] * h[length - 1]) <= 1e-9 * total) length--;
    const std::size_t fade = static_cast<std::size_t>(0.002 * rate);
    h.resize(std::min(h.size(), length + fade));
    for (std::size_t i = length; i < h.size(); i++)
        h[i] *= 1 - static_cast<double>(i - length) / static_cast<double>(fade);
}

}  // namespace

std::optional<ImpulseResponses> build_impulse_responses(const Hrtf &hrtf, const Hrtf *room,
                                                        const RenderSettings &settings, double rate,
                                                        std::string *error, BuildInfo *info) {
    const auto fail = [error](const std::string &why) {
        *error = why;
        return std::nullopt;
    };
    if (!(rate >= kBuilderMinRate && rate <= kBuilderMaxRate)) return fail("unsupported rate");
    std::string why = settings_problem(settings);
    if (!why.empty()) return fail(why);
    if (hrtf.kind != Hrtf::Kind::kFreeField) return fail("the HRTF is not from a free field");
    const bool measured = settings.room == RoomKind::kMeasured && settings.room_amount > 0;
    if (measured && (!room || room->kind != Hrtf::Kind::kRoom)) return fail("no room responses");

    const Head head(hrtf, settings);
    const auto place = [&](double azimuth) {
        return Direction{static_cast<float>(azimuth < 0 ? azimuth + 360 : azimuth),
                         static_cast<float>(settings.elevation)};
    };
    std::array<Direction, VSPK_CHANNELS> speakers;
    speakers[kL] = place(settings.front_angle);
    speakers[kR] = place(-settings.front_angle);
    speakers[kC] = place(0);
    speakers[kLs] = place(settings.side_angle);
    speakers[kRs] = place(-settings.side_angle);
    speakers[kRls] = place(settings.rear_angle);
    speakers[kRrs] = place(-settings.rear_angle);

    // The direct sound, and the delay that all of them have in common.
    std::array<EarSignals, VSPK_CHANNELS> h;
    std::size_t common = ~std::size_t{0};
    for (std::size_t c = 0; c < VSPK_CHANNELS; c++) {
        if (c == kLfe) continue;
        h[c] = head.toward(speakers[c]);
        common = std::min(common, onset(h[c]));
    }

    for (std::size_t c = 0; c < VSPK_CHANNELS; c++) {
        if (c == kLfe || settings.room == RoomKind::kNone || settings.room_amount <= 0) continue;
        const std::size_t direct = onset(h[c]);
        EarSignals more =
            measured ? measured_room(head, *room, settings, speakers[c], direct)
                     : synthetic_room(head, settings, speakers[c], static_cast<std::uint32_t>(c + 1),
                                      direct);
        for (Signal &ear : more)
            for (double &x : ear) x *= settings.room_amount;
        if (info) info->room_db[c] = 10 * std::log10(energy(more) / energy(h[c]) + 1e-20);
        for (std::size_t ear = 0; ear < kEars; ear++) {
            h[c][ear].resize(std::max(h[c][ear].size(), more[ear].size()));
            for (std::size_t i = 0; i < more[ear].size(); i++) h[c][ear][i] += more[ear][i];
        }
    }

    const auto adjust = [&](std::size_t c, double db) {
        for (Signal &ear : h[c])
            for (double &x : ear) x *= from_db(db);
    };
    adjust(kC, settings.center_db);
    for (const std::size_t c : {kLs, kRs}) adjust(c, settings.side_db);
    for (const std::size_t c : {kRls, kRrs}) adjust(c, settings.rear_db);

    // Loudness of independent left and right signals: in the downmix each ear gets one of them,
    // times the gain.
    double power = 0;
    for (const std::size_t c : {kL, kR})
        for (const Signal &ear : h[c]) power += weighted_power(ear, head.rate()) / 2;
    if (!(power > 0) || !std::isfinite(power)) return fail("the HRTF is silent in front");
    const double scale = settings.gain / std::sqrt(power);

    ImpulseResponses result;
    result.rate = rate;
    result.latency_frames = static_cast<std::uint32_t>(std::lround(settings.lead_ms / 1000 * rate));
    const double step = head.rate() / rate;
    if (info) info->seconds = 0;
    for (std::size_t c = 0; c < VSPK_CHANNELS; c++) {
        for (std::size_t ear = 0; ear < kEars; ear++) {
            Signal out;
            if (c == kLfe) {
                out = low_pass(settings.lfe_cutoff, rate, result.latency_frames);
                for (double &x : out) x *= settings.gain * from_db(settings.lfe_db);
            } else {
                const Signal &x = h[c][ear];
                const double start =
                    static_cast<double>(common) - static_cast<double>(result.latency_frames) * step;
                const auto count = static_cast<std::size_t>(
                    std::ceil((static_cast<double>(x.size()) - start) / step));
                out = sample_at(x, start, step, count);
                for (double &v : out) v *= scale * step;
            }
            trim(out, rate);
            result.h[c][ear].assign(out.begin(), out.end());
            for (const float x : result.h[c][ear])
                if (!std::isfinite(x)) return fail("the HRTF gives no usable result");
            if (info) {
                for (const double x : out) info->worst_case[ear] += std::fabs(x);
                info->seconds = std::max(info->seconds, static_cast<double>(out.size()) / rate);
            }
        }
    }
    return result;
}

}  // namespace vspk
