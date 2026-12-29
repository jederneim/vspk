// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <string>
#include <vector>

#include "hrtf.h"

namespace vspk {

// The HRTF that the app brings, as its clients see it. In the settings it is the empty name.
inline constexpr const char *kShippedHrtf = "KU100";

// Whether a file system that ignores case takes both for the same.
bool same_name(const std::string &a, const std::string &b);

// The imported HRTFs (docs/SPEC.md 5.9): a directory with one file each, NAME.vhrtf. Names have been
// checked with valid_hrtf().
class HrtfStore {
public:
    static constexpr std::size_t kMost = 200;

    explicit HrtfStore(std::string directory) : directory_(std::move(directory)) {}

    std::vector<std::string> names() const;  // in the order of the alphabet
    std::string path(const std::string &name) const;

    // Replaces one of the same name. Empty, or the reason why not.
    std::string save(const std::string &name, const Hrtf &hrtf) const;
    // The same; one that has gone already is no error.
    std::string remove(const std::string &name) const;

private:
    const std::string directory_;
};

}  // namespace vspk
