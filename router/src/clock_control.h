// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>

#include "latency_controller.h"
#include "offset_store.h"
#include "rate_estimator.h"
#include "render_report.h"

namespace vspk {

enum class OffsetSource { kNone, kSaved, kMeasured };

struct ClockStatus {
    double ticks_per_frame = 0;  // the clock request for the driver
    double output_ticks_per_frame = 0;  // of the output itself, 0 if nothing is known
    double request_ppm = 0;      // the same as an offset from nominal: offset + correction
    double offset_ppm = 0;       // the output's offset
    OffsetSource source = OffsetSource::kNone;
    double correction_ppm = 0;
    std::optional<double> latency_frames;  // mean since the last update, if measured
};

// Decides at which rate the virtual device should run (SPEC 5.3). Runs on the control thread.
class ClockControl {
public:
    static constexpr double kSaveSeconds = 60;

    // The store may be null; it is not owned.
    ClockControl(double ticks_per_second, OffsetStore *store);

    // Another device, rate or target. Takes the offset measured last for this device and rate, else
    // the saved one.
    void configure(const std::string &device_uid, std::uint32_t rate, std::uint32_t target_frames);

    // The output was started again at the same rate. Keeps the offset and measures it anew.
    void output_restarted();

    // Call once per second for as long as the router runs, also while the output is stopped (then
    // with the last report), and publish the result with vspk_clock_request_store. A report without
    // new callbacks means that the output does not run: the correction returns to 0.
    ClockStatus update(const RenderReport &report, std::uint64_t now);

private:
    void update_offset(const RenderReport &report, std::uint64_t now);
    void update_correction(const RenderReport &report, double seconds);

    double ticks_per_second_;
    OffsetStore *store_;
    std::string device_uid_;
    std::uint32_t rate_ = 0;

    RateEstimator estimator_;
    LatencyController controller_;
    double offset_ppm_ = 0;
    OffsetSource source_ = OffsetSource::kNone;
    std::map<std::pair<std::string, std::uint32_t>, double> measured_;  // in this run

    std::optional<std::uint64_t> last_update_;
    std::optional<std::uint64_t> last_save_;
    std::uint64_t callbacks_ = 0;
    std::uint64_t time_stamps_ = 0;
    std::uint64_t placement_ = 0;
    double latency_sum_ = 0;
    std::uint64_t latency_count_ = 0;
    std::optional<double> latency_;
};

}  // namespace vspk
