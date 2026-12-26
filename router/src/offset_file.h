// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <string>

#include "offset_store.h"

namespace vspk {

// The offsets in a property list: Version (1), and Offsets, a dictionary from device UID to a
// dictionary from the nominal rate, as a string, to ppm. The file is replaced as a whole; one that
// cannot be read counts as empty.
class OffsetFile final : public OffsetStore {
public:
    explicit OffsetFile(std::string path) : path_(std::move(path)) {}

    // ~/Library/Application Support/io.github.jederneim.vspk/rate-offsets.plist, empty if there is
    // no home directory.
    static std::string default_path();

    std::optional<double> load(const std::string &device_uid, std::uint32_t rate) noexcept override;
    void save(const std::string &device_uid, std::uint32_t rate, double ppm) noexcept override;

private:
    std::string path_;
};

}  // namespace vspk
