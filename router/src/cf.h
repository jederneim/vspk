// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <CoreFoundation/CoreFoundation.h>

#include <string>
#include <utility>

namespace vspk {

// Owns a Core Foundation reference.
template <typename T>
class CfRef {
public:
    explicit CfRef(T ref = nullptr) : ref_(ref) {}
    ~CfRef() {
        if (ref_) CFRelease(ref_);
    }
    CfRef(CfRef &&other) noexcept : ref_(std::exchange(other.ref_, nullptr)) {}
    CfRef(const CfRef &) = delete;
    CfRef &operator=(const CfRef &) = delete;
    CfRef &operator=(CfRef &&) = delete;
    explicit operator bool() const { return ref_ != nullptr; }
    T get() const { return ref_; }

private:
    T ref_;
};

// Null if the bytes are not UTF-8.
inline CfRef<CFStringRef> to_cf(const std::string &s) {
    return CfRef<CFStringRef>(
        CFStringCreateWithBytes(nullptr, reinterpret_cast<const UInt8 *>(s.data()),
                                static_cast<CFIndex>(s.size()), kCFStringEncodingUTF8, false));
}

inline std::string to_string(CFStringRef s) {
    if (!s) return {};
    std::string text(
        static_cast<std::size_t>(
            CFStringGetMaximumSizeForEncoding(CFStringGetLength(s), kCFStringEncodingUTF8) + 1),
        '\0');
    if (!CFStringGetCString(s, text.data(), static_cast<CFIndex>(text.size()),
                            kCFStringEncodingUTF8))
        return {};
    text.resize(text.find('\0'));
    return text;
}

}  // namespace vspk
