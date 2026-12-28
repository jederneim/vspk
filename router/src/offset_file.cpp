// SPDX-License-Identifier: BSL-1.0
#include "offset_file.h"

#include <cmath>

#include "cf.h"
#include "plist_file.h"

namespace vspk {
namespace {

constexpr int kVersion = 1;

// The offsets in a file of this version; those of another one are not understood.
CFDictionaryRef offsets_of(CFDictionaryRef root) {
    const auto version = entry<CFNumberRef>(root, CFSTR("Version"), CFNumberGetTypeID());
    int number = 0;
    if (!version || !CFNumberGetValue(version, kCFNumberIntType, &number) || number != kVersion)
        return nullptr;
    return entry<CFDictionaryRef>(root, CFSTR("Offsets"), CFDictionaryGetTypeID());
}

}  // namespace

std::string OffsetFile::default_path() { return support_file("rate-offsets.plist"); }

std::optional<double> OffsetFile::load(const std::string &device_uid,
                                       std::uint32_t rate) noexcept {
    const CfRef<CFDictionaryRef> root = read_plist(path_);
    const CfRef<CFStringRef> uid = to_cf(device_uid), key = to_cf(std::to_string(rate));
    if (!root || !uid || !key) return std::nullopt;
    const auto offsets = offsets_of(root.get());
    const auto device = entry<CFDictionaryRef>(offsets, uid.get(), CFDictionaryGetTypeID());
    const auto number = entry<CFNumberRef>(device, key.get(), CFNumberGetTypeID());
    double ppm = 0;
    if (!number || !CFNumberGetValue(number, kCFNumberDoubleType, &ppm) || !std::isfinite(ppm))
        return std::nullopt;
    return ppm;
}

void OffsetFile::save(const std::string &device_uid, std::uint32_t rate, double ppm) noexcept {
    const CfRef<CFStringRef> uid = to_cf(device_uid), key = to_cf(std::to_string(rate));
    if (path_.empty() || !uid || !key || !std::isfinite(ppm)) return;
    // What other devices and rates have stays.
    const CfRef<CFDictionaryRef> old = read_plist(path_);
    const auto old_offsets = offsets_of(old.get());
    const auto old_device =
        entry<CFDictionaryRef>(old_offsets, uid.get(), CFDictionaryGetTypeID());
    const CfRef<CFMutableDictionaryRef> root = new_dictionary();
    const CfRef<CFMutableDictionaryRef> offsets = new_dictionary(old_offsets);
    const CfRef<CFMutableDictionaryRef> device = new_dictionary(old_device);
    const CfRef<CFNumberRef> number(CFNumberCreate(nullptr, kCFNumberDoubleType, &ppm));
    const CfRef<CFNumberRef> one(CFNumberCreate(nullptr, kCFNumberIntType, &kVersion));
    CFDictionarySetValue(device.get(), key.get(), number.get());
    CFDictionarySetValue(offsets.get(), uid.get(), device.get());
    CFDictionarySetValue(root.get(), CFSTR("Version"), one.get());
    CFDictionarySetValue(root.get(), CFSTR("Offsets"), offsets.get());
    (void)write_plist(path_, root.get());
}

}  // namespace vspk
