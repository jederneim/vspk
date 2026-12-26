// SPDX-License-Identifier: BSL-1.0
#include "offset_file.h"

#include <fcntl.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "cf.h"

namespace vspk {
namespace {

constexpr int kVersion = 1;

constexpr off_t kMaxFileSize = 1 << 20;

CfRef<CFMutableDictionaryRef> new_dictionary(CFDictionaryRef from = nullptr) {
    return CfRef<CFMutableDictionaryRef>(
        from ? CFDictionaryCreateMutableCopy(nullptr, 0, from)
             : CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks,
                                         &kCFTypeDictionaryValueCallBacks));
}

// The entry if it has this type, else null. Not retained.
template <typename T>
T entry(CFDictionaryRef dictionary, CFStringRef key, CFTypeID type) {
    if (!dictionary) return nullptr;
    const auto value = static_cast<CFTypeRef>(CFDictionaryGetValue(dictionary, key));
    return value && CFGetTypeID(value) == type ? static_cast<T>(value) : nullptr;
}

std::vector<UInt8> read_file(const std::string &path) {
    std::vector<UInt8> bytes;
    const int file = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (file < 0) return bytes;
    struct stat info;
    if (fstat(file, &info) == 0 && S_ISREG(info.st_mode) && info.st_size <= kMaxFileSize) {
        bytes.resize(static_cast<std::size_t>(info.st_size));
        if (read(file, bytes.data(), bytes.size()) != static_cast<ssize_t>(bytes.size()))
            bytes.clear();
    }
    close(file);
    return bytes;
}

CfRef<CFDictionaryRef> read_plist(const std::string &path) {
    const std::vector<UInt8> bytes = read_file(path);
    if (bytes.empty()) return CfRef<CFDictionaryRef>();
    const CfRef<CFDataRef> data(
        CFDataCreate(nullptr, bytes.data(), static_cast<CFIndex>(bytes.size())));
    CFPropertyListRef list =
        CFPropertyListCreateWithData(nullptr, data.get(), kCFPropertyListImmutable, nullptr, nullptr);
    if (list && CFGetTypeID(list) != CFDictionaryGetTypeID()) {
        CFRelease(list);
        list = nullptr;
    }
    return CfRef<CFDictionaryRef>(static_cast<CFDictionaryRef>(list));
}

// The offsets in a file of this version; those of another one are not understood.
CFDictionaryRef offsets_of(CFDictionaryRef root) {
    const auto version = entry<CFNumberRef>(root, CFSTR("Version"), CFNumberGetTypeID());
    int number = 0;
    if (!version || !CFNumberGetValue(version, kCFNumberIntType, &number) || number != kVersion)
        return nullptr;
    return entry<CFDictionaryRef>(root, CFSTR("Offsets"), CFDictionaryGetTypeID());
}

// Creates the directories above the file, as far as they are missing.
void make_directories(const std::string &path) {
    for (std::size_t at = path.find('/', 1); at != std::string::npos; at = path.find('/', at + 1))
        mkdir(path.substr(0, at).c_str(), 0700);
}

void write_plist(const std::string &path, CFDictionaryRef dictionary) {
    const CfRef<CFDataRef> data(CFPropertyListCreateData(
        nullptr, dictionary, kCFPropertyListXMLFormat_v1_0, 0, nullptr));
    if (!data) return;
    make_directories(path);
    std::string temporary = path + ".XXXXXX";
    const int file = mkstemp(temporary.data());
    if (file < 0) return;
    const auto size = static_cast<std::size_t>(CFDataGetLength(data.get()));
    const bool written =
        write(file, CFDataGetBytePtr(data.get()), size) == static_cast<ssize_t>(size);
    if (close(file) != 0 || !written || rename(temporary.c_str(), path.c_str()) != 0)
        unlink(temporary.c_str());
}

}  // namespace

std::string OffsetFile::default_path() {
    const char *home = std::getenv("HOME");
    if (!home || home[0] != '/') {
        const struct passwd *user = getpwuid(getuid());
        home = user ? user->pw_dir : nullptr;
    }
    if (!home) return {};
    return std::string(home) +
           "/Library/Application Support/io.github.jederneim.vspk/rate-offsets.plist";
}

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
    write_plist(path_, root.get());
}

}  // namespace vspk
