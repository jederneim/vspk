// SPDX-License-Identifier: BSL-1.0
#include "clock_control.h"

#include <algorithm>
#include <cmath>

#include "vspk/protocol.h"

namespace vspk {
namespace {

// The driver's limit applies to ticks per frame, the reciprocal, so stay a little below.
constexpr double kMaxRequestPpm = VSPK_CLOCK_MAX_PPM - 0.5;

bool usable_offset(double ppm) { return std::fabs(ppm) <= VSPK_CLOCK_MAX_PPM; }

}  // namespace

ClockControl::ClockControl(double ticks_per_second, OffsetStore *store)
    : ticks_per_second_(ticks_per_second), store_(store), estimator_(ticks_per_second) {}

void ClockControl::configure(const std::string &device_uid, std::uint32_t rate,
                             std::uint32_t target_frames) {
    device_uid_ = device_uid;
    rate_ = rate;
    controller_.configure(rate, target_frames);
    estimator_.reset(rate);
    offset_ppm_ = 0;
    source_ = OffsetSource::kNone;
    last_save_.reset();
    if (const auto known = measured_.find({device_uid, rate}); known != measured_.end()) {
        offset_ppm_ = known->second;
        source_ = OffsetSource::kMeasured;
        return;
    }
    const std::optional<double> saved = store_ ? store_->load(device_uid, rate) : std::nullopt;
    if (saved && usable_offset(*saved)) {
        offset_ppm_ = *saved;
        source_ = OffsetSource::kSaved;
    }
}

void ClockControl::output_restarted() {
    estimator_.reset(rate_);
    controller_.reset();
}

void ClockControl::update_offset(const RenderReport &report, std::uint64_t now) {
    if (report.time_stamps == time_stamps_) return;
    time_stamps_ = report.time_stamps;
    estimator_.add(report.output_sample, report.output_host);
    const std::optional<double> estimate = estimator_.offset_ppm();
    if (!estimate || !usable_offset(*estimate)) return;
    offset_ppm_ = *estimate;
    source_ = OffsetSource::kMeasured;
    measured_[{device_uid_, rate_}] = offset_ppm_;
    if (store_ && (!last_save_ || static_cast<double>(now - *last_save_) >=
                                      kSaveSeconds * ticks_per_second_)) {
        store_->save(device_uid_, rate_, offset_ppm_);
        last_save_ = now;
    }
}

void ClockControl::update_correction(const RenderReport &report, double seconds) {
    latency_.reset();
    if (report.placement != placement_) {
        placement_ = report.placement;
        latency_sum_ = 0;
        latency_count_ = 0;
        controller_.reset();
    }
    if (report.latency_count > latency_count_) {
        latency_ = (report.latency_sum - latency_sum_) /
                   static_cast<double>(report.latency_count - latency_count_);
    }
    latency_sum_ = report.latency_sum;
    latency_count_ = report.latency_count;
    // Without callbacks the report is an old one, also in what it says about playing.
    const bool running = report.callbacks != callbacks_;
    callbacks_ = report.callbacks;
    if (running && report.playing) {
        controller_.update(latency_, seconds);
    } else {
        controller_.reset();
    }
}

ClockStatus ClockControl::update(const RenderReport &report, std::uint64_t now) {
    const double seconds =
        last_update_ ? static_cast<double>(now - *last_update_) / ticks_per_second_ : 1;
    last_update_ = now;
    update_offset(report, now);
    update_correction(report, seconds);

    ClockStatus status;
    status.offset_ppm = offset_ppm_;
    status.source = source_;
    status.correction_ppm = controller_.correction_ppm();
    status.request_ppm =
        std::clamp(offset_ppm_ + status.correction_ppm, -kMaxRequestPpm, kMaxRequestPpm);
    status.latency_frames = latency_;
    if (rate_ > 0 && source_ != OffsetSource::kNone)
        status.output_ticks_per_frame = ticks_per_second_ / (rate_ * (1 + offset_ppm_ * 1e-6));
    if (rate_ > 0)
        status.ticks_per_frame = ticks_per_second_ / (rate_ * (1 + status.request_ppm * 1e-6));
    return status;
}

}  // namespace vspk
