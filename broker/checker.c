// SPDX-License-Identifier: BSL-1.0
#include "checker.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "requirement.h"

#define CHECKER_ARGUMENT "check-code"

enum { TOKEN_WORDS = sizeof(audit_token_t) / sizeof(unsigned), TOKEN_TEXT = TOKEN_WORDS * 9 };

typedef struct {
    uint32_t code;  // vspk_code_check
    char why[156];
} check_result;
_Static_assert(sizeof(check_result) <= PIPE_BUF, "written in one piece");

// ---- The checker process: PROGRAM check-code DIRECTORY OWNER TOKEN, result on standard output

void vspk_checker_main(int argc, char **argv) {
    if (argc != 5 || strcmp(argv[1], CHECKER_ARGUMENT) != 0) return;
    // In case the broker dies first and cannot end this process.
    alarm(VSPK_CHECK_SECONDS + 1);

    audit_token_t token;
    const char *text = argv[4];
    for (size_t i = 0; i < TOKEN_WORDS; i++) {
        char *end = NULL;
        token.val[i] = (unsigned)strtoul(text, &end, 16);
        if (end == text) _exit(2);
        text = end;
    }
    check_result result;
    memset(&result, 0, sizeof result);
    result.code = vspk_requirement_check(argv[2], (uid_t)strtoul(argv[3], NULL, 10), &token,
                                         result.why, sizeof result.why);
    _exit(write(STDOUT_FILENO, &result, sizeof result) == sizeof result ? 0 : 1);
}

// ---- The broker's side

static int64_t milliseconds(void) {
    return (int64_t)(clock_gettime_nsec_np(CLOCK_MONOTONIC) / 1000000);
}

static int spawn_checker(const char *directory, uid_t owner, const audit_token_t *token,
                         int output, pid_t *child) {
    char path[PATH_MAX], owner_text[16], token_text[TOKEN_TEXT + 1];
    uint32_t path_size = sizeof path;
    if (_NSGetExecutablePath(path, &path_size) != 0) return ENAMETOOLONG;
    snprintf(owner_text, sizeof owner_text, "%u", owner);
    for (size_t i = 0; i < TOKEN_WORDS; i++)
        snprintf(token_text + i * 9, sizeof token_text - i * 9, "%08x ", token->val[i]);
    char argument[] = CHECKER_ARGUMENT;
    char *arguments[] = {path, argument, (char *)(uintptr_t)directory, owner_text, token_text, NULL};
    char *environment[] = {NULL};

    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attributes;
    int error = posix_spawn_file_actions_init(&actions);
    if (error) return error;
    error = posix_spawnattr_init(&attributes);
    if (!error) {
        // The child gets these three files and nothing else.
        error = posix_spawnattr_setflags(&attributes, POSIX_SPAWN_CLOEXEC_DEFAULT);
        if (!error)
            error = posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
        if (!error) error = posix_spawn_file_actions_adddup2(&actions, output, STDOUT_FILENO);
        if (!error)
            error = posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
        if (!error) error = posix_spawn(child, path, &actions, &attributes, arguments, environment);
        posix_spawnattr_destroy(&attributes);
    }
    posix_spawn_file_actions_destroy(&actions);
    return error;
}

// Reads one result; false if it does not come in time or not at all.
static bool read_result(int fd, check_result *result) {
    const int64_t end = milliseconds() + VSPK_CHECK_SECONDS * 1000;
    size_t count = 0;
    while (count < sizeof *result) {
        const int64_t left = end - milliseconds();
        struct pollfd wanted = {.fd = fd, .events = POLLIN};
        if (left <= 0) return false;
        const int ready = poll(&wanted, 1, (int)left);
        if (ready < 0 && errno != EINTR) return false;
        if (ready <= 0) continue;
        const ssize_t got = read(fd, (char *)result + count, sizeof *result - count);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) return false;
        count += (size_t)got;
    }
    return true;
}

vspk_code_check vspk_checker_run(const char *directory, uid_t owner, const audit_token_t *token,
                                 char *why, size_t size) {
    int ends[2];
    pid_t child = 0;
    check_result result;
    if (pipe(ends) != 0) {
        snprintf(why, size, "pipe: %d", errno);
        return VSPK_CODE_UNFINISHED;
    }
    const int error = spawn_checker(directory, owner, token, ends[1], &child);
    close(ends[1]);
    const bool answered = !error && read_result(ends[0], &result);
    close(ends[0]);
    if (error) {
        snprintf(why, size, "cannot start the code check: %d", error);
        return VSPK_CODE_UNFINISHED;
    }
    // Not waited for yet, so the process ID is still the child's.
    kill(child, SIGKILL);
    while (waitpid(child, NULL, 0) < 0 && errno == EINTR) continue;
    if (!answered) {
        snprintf(why, size, "the code check did not finish");
        return VSPK_CODE_UNFINISHED;
    }
    result.why[sizeof result.why - 1] = 0;
    snprintf(why, size, "%s", result.why);
    return (vspk_code_check)result.code;
}
