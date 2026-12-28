// SPDX-License-Identifier: BSL-1.0
#include "import_process.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstring>

namespace vspk {
namespace {

struct Pipe {
    int ends[2] = {-1, -1};
    bool open() {
        if (pipe(ends) != 0) return false;
        // Another thread may start a program at any time.
        fcntl(ends[0], F_SETFD, FD_CLOEXEC);
        fcntl(ends[1], F_SETFD, FD_CLOEXEC);
        return true;
    }
    void close_end(int i) {
        if (ends[i] >= 0) close(ends[i]);
        ends[i] = -1;
    }
    ~Pipe() {
        close_end(0);
        close_end(1);
    }
};

int start(const std::string &program, Hrtf::Kind kind, int in, int out, int messages, pid_t *child) {
    std::string path = program, command = "import-hrtf", room = "--room";
    char *arguments[] = {path.data(), command.data(),
                         kind == Hrtf::Kind::kRoom ? room.data() : nullptr, nullptr};
    char *environment[] = {nullptr};
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attributes;
    int error = posix_spawn_file_actions_init(&actions);
    if (error) return error;
    error = posix_spawnattr_init(&attributes);
    if (!error) {
        // The child gets these three files and nothing else, and the default signal handling.
        sigset_t signals;
        sigemptyset(&signals);
        posix_spawnattr_setsigmask(&attributes, &signals);
        sigfillset(&signals);
        posix_spawnattr_setsigdefault(&attributes, &signals);
        error = posix_spawnattr_setflags(&attributes, POSIX_SPAWN_CLOEXEC_DEFAULT |
                                                          POSIX_SPAWN_SETSIGMASK |
                                                          POSIX_SPAWN_SETSIGDEF);
        if (!error) error = posix_spawn_file_actions_adddup2(&actions, in, STDIN_FILENO);
        if (!error) error = posix_spawn_file_actions_adddup2(&actions, out, STDOUT_FILENO);
        if (!error) error = posix_spawn_file_actions_adddup2(&actions, messages, STDERR_FILENO);
        if (!error)
            error = posix_spawn(child, path.c_str(), &actions, &attributes, arguments, environment);
        posix_spawnattr_destroy(&attributes);
    }
    posix_spawn_file_actions_destroy(&actions);
    return error;
}

// The last line of what the child wrote before it ended, only printable ASCII. Before it there may be
// something from the system's libraries.
std::string message_of(int descriptor) {
    char text[4096];
    fcntl(descriptor, F_SETFL, O_NONBLOCK);
    ssize_t end = read(descriptor, text, sizeof text);
    while (end > 0 && text[end - 1] == '\n') end--;
    ssize_t start = end > 0 ? end : 0;
    while (start > 0 && text[start - 1] != '\n' && end - start < 200) start--;
    std::string line;
    for (ssize_t i = start; i < end; i++) line += text[i] >= ' ' && text[i] <= '~' ? text[i] : '?';
    return line;
}

}  // namespace

std::optional<Hrtf> import_hrtf(const std::string &program, int sofa_file, std::string *error,
                                double seconds, Hrtf::Kind kind) {
    Pipe result, messages;
    pid_t child = 0;
    int code = result.open() && messages.open() ? 0 : errno;
    if (!code) code = start(program, kind, sofa_file, result.ends[1], messages.ends[1], &child);
    if (code) {
        *error = std::string("cannot start the import: ") + std::strerror(code);
        return std::nullopt;
    }
    result.close_end(1);
    messages.close_end(1);
    std::string why;
    std::optional<Hrtf> hrtf = read_hrtf(result.ends[0], seconds, &why);
    // If all of it is here, the process has nothing left to do. Not waited for yet, so the process
    // ID is still the child's.
    kill(child, SIGKILL);
    int status = 0;
    while (waitpid(child, &status, 0) < 0 && errno == EINTR) continue;
    if (hrtf && hrtf->kind != kind) {
        hrtf.reset();
        why = "wrong kind";
    }
    if (hrtf) return hrtf;
    const std::string said = message_of(messages.ends[0]);
    if (WIFEXITED(status) && !said.empty()) *error = said;
    else if (WIFSIGNALED(status) && WTERMSIG(status) != SIGKILL) *error = "the import crashed";
    else *error = "the import failed: " + why;
    return std::nullopt;
}

}  // namespace vspk
