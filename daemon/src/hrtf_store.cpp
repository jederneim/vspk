// SPDX-License-Identifier: BSL-1.0
#include "hrtf_store.h"

#include <dirent.h>
#include <errno.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>

#include "cf.h"
#include "messages.h"
#include "plist_file.h"

namespace vspk {
namespace {

constexpr char kSuffix[] = ".vhrtf";
constexpr std::size_t kSuffixSize = sizeof kSuffix - 1;

}  // namespace

bool same_name(const std::string &a, const std::string &b) {
    const CfRef<CFStringRef> x = to_cf(a), y = to_cf(b);
    return x && y &&
           CFStringCompare(x.get(), y.get(), kCFCompareCaseInsensitive | kCFCompareNonliteral) ==
               kCFCompareEqualTo;
}

std::string HrtfStore::path(const std::string &name) const {
    return directory_ + "/" + name + kSuffix;
}

std::vector<std::string> HrtfStore::names() const {
    std::vector<std::string> all;
    DIR *const directory = opendir(directory_.c_str());
    if (!directory) return all;
    while (const struct dirent *entry = readdir(directory)) {
        std::string name = entry->d_name;
        if (entry->d_type != DT_REG || name.size() <= kSuffixSize ||
            name.compare(name.size() - kSuffixSize, kSuffixSize, kSuffix) != 0)
            continue;
        name.resize(name.size() - kSuffixSize);
        if (valid_hrtf(name) && !same_name(name, kShippedHrtf)) all.push_back(std::move(name));
    }
    closedir(directory);
    std::sort(all.begin(), all.end());
    // More can only come from somebody else. A message has room for so many.
    if (all.size() > kMost) all.resize(kMost);
    return all;
}

std::string HrtfStore::save(const std::string &name, const Hrtf &hrtf) const {
    const std::vector<std::string> there = names();
    bool replaces = false;
    for (const std::string &other : there) {
        if (other == name) replaces = true;
        else if (same_name(other, name)) return "there is already an HRTF named " + other;
    }
    if (!replaces && there.size() >= kMost) return "there are too many HRTFs";
    const std::vector<unsigned char> bytes = encode_hrtf(hrtf);
    return replace_file(path(name), bytes.data(), bytes.size()) ? "" : "the HRTF cannot be saved";
}

std::string HrtfStore::remove(const std::string &name) const {
    if (unlink(path(name).c_str()) == 0 || errno == ENOENT) return "";
    return std::string("the HRTF cannot be deleted: ") + std::strerror(errno);
}

}  // namespace vspk
