// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <CoreFoundation/CoreFoundation.h>

#include <string>

#include "cf.h"

namespace vspk {

// ~/Library/Application Support/io.github.jederneim.vspk/NAME (docs/SPEC.md 2.1). Empty without a home
// directory.
std::string support_file(const std::string &name);

// The dictionary in a property list; null if there is none, or if it cannot be read. The latter also
// sets *damaged, unless that is null.
CfRef<CFDictionaryRef> read_plist(const std::string &path, bool *damaged = nullptr);

// Replaces the file as a whole. Both create its directory.
bool replace_file(const std::string &path, const void *data, std::size_t size);
bool write_plist(const std::string &path, CFDictionaryRef dictionary);

CfRef<CFMutableDictionaryRef> new_dictionary(CFDictionaryRef from = nullptr);

// The entry if it has this type, else null. Not retained. The dictionary may be null.
template <typename T>
T entry(CFDictionaryRef dictionary, CFStringRef key, CFTypeID type) {
    if (!dictionary) return nullptr;
    const auto value = static_cast<CFTypeRef>(CFDictionaryGetValue(dictionary, key));
    return value && CFGetTypeID(value) == type ? static_cast<T>(value) : nullptr;
}

}  // namespace vspk
