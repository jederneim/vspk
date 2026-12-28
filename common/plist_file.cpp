// SPDX-License-Identifier: BSL-1.0
#include "plist_file.h"

#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <vector>

namespace vspk {
namespace {

constexpr off_t kMaxFileSize = 1 << 20;

// False if there is something that cannot be read. Without a file it is empty.
bool read_file(const std::string &path, std::vector<UInt8> *bytes) {
    const int file = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (file < 0) return errno == ENOENT;
    struct stat info;
    bool good = fstat(file, &info) == 0 && S_ISREG(info.st_mode) && info.st_size > 0 &&
                info.st_size <= kMaxFileSize;
    if (good) {
        bytes->resize(static_cast<std::size_t>(info.st_size));
        good = read(file, bytes->data(), bytes->size()) == static_cast<ssize_t>(bytes->size());
    }
    close(file);
    return good;
}

// Creates the directories above the file, as far as they are missing.
void make_directories(const std::string &path) {
    for (std::size_t at = path.find('/', 1); at != std::string::npos; at = path.find('/', at + 1))
        mkdir(path.substr(0, at).c_str(), 0700);
}

}  // namespace

std::string support_file(const std::string &name) {
    const char *home = std::getenv("HOME");
    if (!home || home[0] != '/') {
        const struct passwd *user = getpwuid(getuid());
        home = user ? user->pw_dir : nullptr;
    }
    if (!home) return {};
    return std::string(home) + "/Library/Application Support/io.github.jederneim.vspk/" + name;
}

CfRef<CFMutableDictionaryRef> new_dictionary(CFDictionaryRef from) {
    return CfRef<CFMutableDictionaryRef>(
        from ? CFDictionaryCreateMutableCopy(nullptr, 0, from)
             : CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks,
                                         &kCFTypeDictionaryValueCallBacks));
}

CfRef<CFDictionaryRef> read_plist(const std::string &path, bool *damaged) {
    std::vector<UInt8> bytes;
    const bool readable = read_file(path, &bytes);
    CFPropertyListRef list = nullptr;
    if (readable && !bytes.empty()) {
        const CfRef<CFDataRef> data(
            CFDataCreate(nullptr, bytes.data(), static_cast<CFIndex>(bytes.size())));
        list = CFPropertyListCreateWithData(nullptr, data.get(), kCFPropertyListImmutable, nullptr,
                                            nullptr);
        if (list && CFGetTypeID(list) != CFDictionaryGetTypeID()) {
            CFRelease(list);
            list = nullptr;
        }
    }
    if (damaged) *damaged = !readable || (!bytes.empty() && !list);
    return CfRef<CFDictionaryRef>(static_cast<CFDictionaryRef>(list));
}

bool replace_file(const std::string &path, const void *data, std::size_t size) {
    make_directories(path);
    std::string temporary = path + ".XXXXXX";
    const int file = mkstemp(temporary.data());
    if (file < 0) return false;
    const auto *bytes = static_cast<const char *>(data);
    while (size > 0) {
        const ssize_t written = write(file, bytes, size);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) break;
        bytes += written;
        size -= static_cast<std::size_t>(written);
    }
    if (close(file) == 0 && size == 0 && rename(temporary.c_str(), path.c_str()) == 0) return true;
    unlink(temporary.c_str());
    return false;
}

bool write_plist(const std::string &path, CFDictionaryRef dictionary) {
    const CfRef<CFDataRef> data(CFPropertyListCreateData(
        nullptr, dictionary, kCFPropertyListXMLFormat_v1_0, 0, nullptr));
    return data && replace_file(path, CFDataGetBytePtr(data.get()),
                                static_cast<std::size_t>(CFDataGetLength(data.get())));
}

}  // namespace vspk
