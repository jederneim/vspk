// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace vspk {

// Keeps the measured rate offsets between runs, one for each device and nominal rate (F-15).
// Called on the control thread, so it may read and write files. Must not throw: a failure to load
// is an empty result, a failure to save is ignored.
class OffsetStore {
public:
    virtual ~OffsetStore() = default;
    virtual std::optional<double> load(const std::string &device_uid,
                                       std::uint32_t rate) noexcept = 0;
    virtual void save(const std::string &device_uid, std::uint32_t rate, double ppm) noexcept = 0;
};

}  // namespace vspk
