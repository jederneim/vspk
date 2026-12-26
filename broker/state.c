// SPDX-License-Identifier: BSL-1.0
#include "state.h"

#include <CoreFoundation/CoreFoundation.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

#define TEMPORARY_FILE VSPK_STATE_FILE ".new"

enum { MAX_FILE = 16384, FILE_VERSION = 1 };

static const CFStringRef key_version = CFSTR("Version");
static const CFStringRef key_configured = CFSTR("Configured");
static const CFStringRef key_rates = CFSTR("Rates");
static const CFStringRef key_output_rate = CFSTR("OutputRate");

bool vspk_state_from_config(const vspk_config *config, vspk_config *out) {
    vspk_config c;
    if (!vspk_config_sanitize(config, &c)) return false;
    c.latency_frames = 0;
    *out = c;
    return true;
}

// ---- Writing

static bool set_number(CFMutableDictionaryRef dictionary, CFStringRef key, uint32_t value) {
    const int64_t wide = value;
    CFNumberRef number = CFNumberCreate(NULL, kCFNumberSInt64Type, &wide);
    if (!number) return false;
    CFDictionarySetValue(dictionary, key, number);
    CFRelease(number);
    return true;
}

static CFDataRef copy_encoded(const vspk_config *c) {
    CFDataRef data = NULL;
    CFMutableDictionaryRef dictionary = CFDictionaryCreateMutable(
        NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFMutableArrayRef rates = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    bool ok = dictionary && rates;
    for (uint32_t i = 0; ok && i < c->rate_count; i++) {
        const int64_t wide = c->rates[i];
        CFNumberRef number = CFNumberCreate(NULL, kCFNumberSInt64Type, &wide);
        ok = number != NULL;
        if (!ok) break;
        CFArrayAppendValue(rates, number);
        CFRelease(number);
    }
    if (ok && set_number(dictionary, key_version, FILE_VERSION) &&
        set_number(dictionary, key_output_rate, c->output_rate)) {
        CFDictionarySetValue(dictionary, key_configured,
                             c->configured ? kCFBooleanTrue : kCFBooleanFalse);
        CFDictionarySetValue(dictionary, key_rates, rates);
        data = CFPropertyListCreateData(NULL, dictionary, kCFPropertyListXMLFormat_v1_0, 0, NULL);
    }
    if (rates) CFRelease(rates);
    if (dictionary) CFRelease(dictionary);
    return data;
}

static bool write_all(int fd, const UInt8 *bytes, size_t count) {
    while (count > 0) {
        const ssize_t written = write(fd, bytes, count);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) return false;
        bytes += written;
        count -= (size_t)written;
    }
    return true;
}

bool vspk_state_save(const char *directory, const vspk_config *config) {
    vspk_config c;
    if (!vspk_state_from_config(config, &c)) {
        errno = EINVAL;
        return false;
    }
    CFDataRef data = copy_encoded(&c);
    if (!data) {
        errno = ENOMEM;
        return false;
    }
    bool ok = false;
    int error = 0;
    const int dir = open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir >= 0) {
        // Always the same name, so that a crash leaves at most one file behind. It is removed
        // first, so that whatever is there is neither followed nor written to.
        unlinkat(dir, TEMPORARY_FILE, 0);
        const int fd = openat(dir, TEMPORARY_FILE,
                              O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
        if (fd >= 0) {
            ok = write_all(fd, CFDataGetBytePtr(data), (size_t)CFDataGetLength(data)) &&
                 fsync(fd) == 0;
            if (!ok) error = errno;
            if (close(fd) != 0 && ok) {
                ok = false;
                error = errno;
            }
            if (ok && renameat(dir, TEMPORARY_FILE, dir, VSPK_STATE_FILE) != 0) {
                ok = false;
                error = errno;
            }
            if (!ok) unlinkat(dir, TEMPORARY_FILE, 0);
        } else {
            error = errno;
        }
        close(dir);
    } else {
        error = errno;
    }
    CFRelease(data);
    errno = error;
    return ok;
}

// ---- Reading. The file is only as good as whatever wrote it, so every type and range is checked.

static CFDataRef copy_file(int fd) {
    static UInt8 bytes[MAX_FILE + 1];
    size_t count = 0;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) return NULL;
    while (count < sizeof bytes) {
        const ssize_t got = read(fd, bytes + count, sizeof bytes - count);
        if (got < 0 && errno == EINTR) continue;
        if (got < 0) return NULL;
        if (got == 0) return CFDataCreate(NULL, bytes, (CFIndex)count);
        count += (size_t)got;
    }
    return NULL;  // too long
}

static bool is_integer(CFTypeRef value) {
    return value && CFGetTypeID(value) == CFNumberGetTypeID() && !CFNumberIsFloatType(value);
}

static bool to_u32(CFTypeRef value, uint32_t *out) {
    int64_t wide = 0;
    if (!is_integer(value) ||
        !CFNumberGetValue(value, kCFNumberSInt64Type, &wide) || wide < 0 || wide > UINT32_MAX)
        return false;
    *out = (uint32_t)wide;
    return true;
}

static bool decode(CFTypeRef plist, vspk_config *out) {
    vspk_config c;
    uint32_t version = 0;
    memset(&c, 0, sizeof c);
    if (!plist || CFGetTypeID(plist) != CFDictionaryGetTypeID()) return false;
    CFDictionaryRef dictionary = plist;
    CFTypeRef configured = CFDictionaryGetValue(dictionary, key_configured);
    CFTypeRef rates = CFDictionaryGetValue(dictionary, key_rates);
    if (!to_u32(CFDictionaryGetValue(dictionary, key_version), &version) ||
        version != FILE_VERSION || !configured || CFGetTypeID(configured) != CFBooleanGetTypeID())
        return false;
    c.configured = CFBooleanGetValue(configured);
    if (c.configured) {
        if (!to_u32(CFDictionaryGetValue(dictionary, key_output_rate), &c.output_rate) || !rates ||
            CFGetTypeID(rates) != CFArrayGetTypeID())
            return false;
        const CFIndex count = CFArrayGetCount(rates);
        if (count > (CFIndex)VSPK_MAX_RATES) return false;
        for (CFIndex i = 0; i < count; i++) {
            CFTypeRef rate = CFArrayGetValueAtIndex(rates, i);
            if (!is_integer(rate)) return false;
            // One that does not even fit is left out, like any other rate out of range.
            if (to_u32(rate, &c.rates[c.rate_count])) c.rate_count++;
        }
    }
    return vspk_state_from_config(&c, out);
}

vspk_state_result vspk_state_load(const char *directory, vspk_config *out) {
    const int dir = open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir < 0) return errno == ENOENT ? VSPK_STATE_MISSING : VSPK_STATE_UNUSABLE;
    const int fd = openat(dir, VSPK_STATE_FILE, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    const int error = errno;
    close(dir);
    if (fd < 0) return error == ENOENT ? VSPK_STATE_MISSING : VSPK_STATE_UNUSABLE;

    vspk_state_result result = VSPK_STATE_UNUSABLE;
    CFDataRef data = copy_file(fd);
    close(fd);
    if (data) {
        CFPropertyListRef plist =
            CFPropertyListCreateWithData(NULL, data, kCFPropertyListImmutable, NULL, NULL);
        if (decode(plist, out)) result = VSPK_STATE_LOADED;
        if (plist) CFRelease(plist);
        CFRelease(data);
    }
    return result;
}
