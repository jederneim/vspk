// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <CoreFoundation/CoreFoundation.h>

#include <string>

#include "cf.h"
#include "messages.h"
#include "plist_file.h"

namespace vspk {

// settings.plist (docs/SPEC.md 11).
class SettingsFile {
public:
    explicit SettingsFile(std::string path) : path_(std::move(path)) {}

    // What the file has; defaults for what is missing or out of range. A file that cannot be read is
    // renamed to NAME.damaged, and *problem says so.
    Settings load(std::string *problem);

    // Replaces the file. Keys that load() did not know stay as they were.
    // Nothing has changed if it fails.
    bool save(const Settings &settings);

private:
    const std::string path_;
    CfRef<CFMutableDictionaryRef> loaded_ = new_dictionary();
};

}  // namespace vspk
