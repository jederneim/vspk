// SPDX-License-Identifier: BSL-1.0
#include "control.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <sstream>
#include <utility>

namespace {

constexpr std::size_t kMaxLine = 65536;

}  // namespace

std::optional<vspk_mode> parse_mode(const std::string &name) {
    if (name == "always") return VSPK_MODE_ALWAYS;
    if (name == "on-demand") return VSPK_MODE_ON_DEMAND;
    if (name == "apps") return VSPK_MODE_APPS;
    return std::nullopt;
}

std::optional<ControlCommand> parse_control(const std::string &line) {
    std::istringstream words(line);
    std::string name, value, word;
    words >> name >> value;
    std::vector<std::string> more;
    while (words >> word) more.push_back(word);
    if (value.empty()) return std::nullopt;

    ControlCommand command;
    if (name == "mode") {
        command.mode = parse_mode(value);
        command.apps = std::move(more);
        // Apps belong to the mode of that name, and it is useless without any.
        if (!command.mode || (*command.mode == VSPK_MODE_APPS) == command.apps.empty())
            return std::nullopt;
        return command;
    }
    if ((name == "hold" || name == "gain") && more.empty()) {
        const bool hold = name == "hold";
        char *end = nullptr;
        const double number = std::strtod(value.c_str(), &end);
        if (*end || !(number >= 0 && number <= (hold ? VSPK_MAX_HOLD_SECONDS : 16)))
            return std::nullopt;
        if (hold) command.hold = number;
        else command.gain = static_cast<float>(number);
        return command;
    }
    return std::nullopt;
}

ControlReader::~ControlReader() {
    if (source_) {
        dispatch_source_cancel(source_);
        // Waits for the handler, and there will be no other.
        dispatch_sync(queue_, ^{
        });
        dispatch_release(source_);
        dispatch_release(queue_);
    }
    if (file_ > 0) close(file_);
}

bool ControlReader::open(const std::string &path,
                         std::function<void(const std::string &)> on_line) {
    if (path == "-") {
        file_ = STDIN_FILENO;
    } else {
        // Also for writing: so it opens at once, and does not end when a writer goes.
        file_ = ::open(path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
        struct stat status {};
        if (file_ < 0 || fstat(file_, &status) != 0 || !S_ISFIFO(status.st_mode)) return false;
    }
    on_line_ = std::move(on_line);
    queue_ = dispatch_queue_create("io.github.jederneim.vspk.commands", nullptr);
    source_ = dispatch_source_create(DISPATCH_SOURCE_TYPE_READ, static_cast<uintptr_t>(file_), 0,
                                     queue_);
    dispatch_source_set_event_handler(source_, ^{
      read();
    });
    dispatch_resume(source_);
    return true;
}

void ControlReader::read() {
    char bytes[1024];
    const ssize_t count = ::read(file_, bytes, sizeof bytes);
    if (count < 0 && (errno == EAGAIN || errno == EINTR)) return;
    if (count <= 0) {
        if (!rest_.empty()) on_line_(rest_);
        dispatch_source_cancel(source_);  // the end of standard input
        return;
    }
    rest_.append(bytes, static_cast<std::size_t>(count));
    for (std::size_t end; (end = rest_.find('\n')) != std::string::npos;) {
        const std::string line = rest_.substr(0, end);
        rest_.erase(0, end + 1);
        on_line_(line);
    }
    if (rest_.size() > kMaxLine) rest_.clear();
}
