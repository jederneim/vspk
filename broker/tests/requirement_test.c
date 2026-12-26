// SPDX-License-Identifier: BSL-1.0
//
// router.req (docs/SPEC.md 3.1): which files are believed, and which processes satisfy them. The
// user who runs the test takes the place of root.

#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mach/mach.h>
#include <spawn.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "check.h"
#include "requirement.h"

#define COUNT(array) (sizeof(array) / sizeof *(array))
#define SIZE_LIMIT 4096

static const char other_code[] = "identifier \"io.github.jederneim.vspk.somebody-else\"";
static const char not_other_code[] = "!identifier \"io.github.jederneim.vspk.somebody-else\"";

static unsigned cases;
static char base[PATH_MAX];       // everything is in here
static char directory[PATH_MAX];  // base/etc
static char file[PATH_MAX];       // base/etc/router.req
static char other[PATH_MAX];      // base/other

// ------------------------------------------------------------------------------------------------
// Files

static void run(const char *const arguments[]) {
    char *environment[] = {NULL};
    pid_t pid = 0;
    int status = 0;
    CHECK(posix_spawn(&pid, arguments[0], NULL, NULL, (char *const *)(uintptr_t)arguments,
                      environment) == 0);
    CHECK(waitpid(pid, &status, 0) == pid);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

static void write_file(const char *path, const void *data, size_t size) {
    const int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    CHECK(fd >= 0);
    CHECK(write(fd, data, size) == (ssize_t)size);
    CHECK(fchmod(fd, 0644) == 0);
    CHECK(close(fd) == 0);
}

// A fresh directory without router.req.
static void reset(void) {
    run((const char *const[]){"/bin/rm", "-rf", directory, other, NULL});
    CHECK(mkdir(directory, 0755) == 0);
    CHECK(chmod(directory, 0755) == 0);
}

static void reset_with(const char *text) {
    reset();
    write_file(file, text, strlen(text));
}

// ------------------------------------------------------------------------------------------------
// vspk_requirement_copy

// Reads the requirement and checks the reason: there is one after a failure, terminated.
static bool usable_from(const char *from, uid_t owner) {
    char why[256];
    memset(why, 'Z', sizeof why);
    SecRequirementRef requirement = vspk_requirement_copy(from, owner, why, sizeof why);
    if (requirement) {
        CHECK(CFGetTypeID(requirement) == SecRequirementGetTypeID());
        CFRelease(requirement);
        return true;
    }
    CHECK(memchr(why, 0, sizeof why) != NULL);
    CHECK(why[0] != 0 && why[0] != 'Z');
    return false;
}

static void expect_from(const char *name, const char *from, uid_t owner, bool usable) {
    cases++;
    if (usable_from(from, owner) == usable) return;
    fprintf(stderr, "%s: expected to be %s\n", name, usable ? "usable" : "refused");
    exit(1);
}

static void expect(const char *name, bool usable) {
    expect_from(name, directory, getuid(), usable);
}

static void test_modes(void) {
    static const struct {
        mode_t mode;
        bool usable;
    } files[] = {{0644, true},  {0600, true},  {0444, true},  {0400, true},  {0755, true},
                 {0664, false}, {0646, false}, {0666, false}, {0620, false}, {0602, false}},
      directories[] = {{0755, true},  {0700, true},  {0555, true},  {0775, false},
                       {0757, false}, {0777, false}, {0720, false}, {0702, false},
                       {01777, false}};
    char name[64];
    for (size_t i = 0; i < COUNT(files); i++) {
        reset_with(not_other_code);
        CHECK(chmod(file, files[i].mode) == 0);
        snprintf(name, sizeof name, "file with mode %04o", files[i].mode);
        expect(name, files[i].usable);
    }
    for (size_t i = 0; i < COUNT(directories); i++) {
        reset_with(not_other_code);
        CHECK(chmod(directory, directories[i].mode) == 0);
        snprintf(name, sizeof name, "directory with mode %04o", directories[i].mode);
        expect(name, directories[i].usable);
        CHECK(chmod(directory, 0755) == 0);
    }
}

static void test_owner(void) {
    reset_with(not_other_code);
    expect("owner", true);
    expect_from("another owner", directory, getuid() + 1, false);
    expect_from("no owner", directory, (uid_t)-1, false);
    if (getuid() != 0) expect_from("root expected as owner", directory, 0, false);
}

static void test_missing(void) {
    reset();
    expect("missing file", false);
    expect_from("missing directory", other, getuid(), false);
    write_file(other, not_other_code, strlen(not_other_code));
    expect_from("file as the directory", other, getuid(), false);
}

static void test_kinds(void) {
    reset();
    write_file(other, not_other_code, strlen(not_other_code));
    CHECK(symlink(other, file) == 0);
    expect("link to a good file", false);

    reset();
    CHECK(symlink(other, file) == 0);
    expect("dangling link", false);

    reset();
    CHECK(mkfifo(file, 0644) == 0);
    expect("FIFO", false);

    reset();
    CHECK(mkdir(file, 0755) == 0);
    expect("directory as the file", false);

    reset_with(not_other_code);
    CHECK(symlink(directory, other) == 0);
    expect_from("link to a good directory", other, getuid(), false);
    CHECK(chmod(directory, 0777) == 0);
    expect_from("link to an unsafe directory", other, getuid(), false);
}

static void test_content(void) {
    static const char *const bad[] = {
        "", " ", " \t\r\n\n ", "this is not a requirement", "identifier", "identifier \"x",
        "identifier \"x\" and", "identifier \"x\" identifier \"y\"", "cdhash H\"12\" or (",
        "\xFF\xFE\x80", "identifier \"\xC3\x28\" or"};
    char name[64];
    for (size_t i = 0; i < COUNT(bad); i++) {
        reset_with(bad[i]);
        snprintf(name, sizeof name, "bad content %zu", i);
        expect(name, false);
    }

    reset_with("identifier \"x\"\n");
    expect("line end", true);
    reset_with("  identifier \"x\"\n  or cdhash H\"0123456789012345678901234567890123456789\"\n");
    expect("several lines", true);

    static const char with_null[] = "identifier \"x\"\0 nonsense";
    reset();
    write_file(file, with_null, sizeof with_null - 1);
    expect("a null byte", false);

    static char padded[SIZE_LIMIT + 1];
    memset(padded, ' ', sizeof padded);
    memcpy(padded, other_code, strlen(other_code));
    reset();
    write_file(file, padded, SIZE_LIMIT);
    expect("4096 bytes", true);
    write_file(file, padded, SIZE_LIMIT + 1);
    expect("4097 bytes", false);
    CHECK(truncate(file, (off_t)1 << 30) == 0);
    expect("1 GB", false);
}

static void test_access_control_lists(void) {
    // "Any access control list on either makes it unusable", whatever it says.
    static const char *const entries[] = {"everyone allow write", "everyone allow read",
                                          "everyone deny delete"};
    for (size_t i = 0; i < COUNT(entries); i++) {
        const char *const paths[] = {file, directory};
        for (size_t p = 0; p < COUNT(paths); p++) {
            char name[96];
            reset_with(not_other_code);
            expect("before the list", true);
            run((const char *const[]){"/bin/chmod", "+a", entries[i], paths[p], NULL});
            snprintf(name, sizeof name, "%s: %s", p == 0 ? "file" : "directory", entries[i]);
            expect(name, false);
            run((const char *const[]){"/bin/chmod", "-N", paths[p], NULL});
            expect("after removing the list", true);
        }
    }
}

// The reason is cut to the size of the buffer.
static void test_short_reason(void) {
    reset();
    for (size_t size = 1; size <= 16; size++) {
        char why[24];
        memset(why, 'Z', sizeof why);
        CHECK(vspk_requirement_copy(directory, getuid(), why, size) == NULL);
        CHECK(memchr(why, 0, size) != NULL);
        for (size_t i = size; i < sizeof why; i++) CHECK(why[i] == 'Z');
    }
    cases++;
}

// ------------------------------------------------------------------------------------------------
// vspk_requirement_check

static audit_token_t own_token(void) {
    audit_token_t token;
    mach_msg_type_number_t count = TASK_AUDIT_TOKEN_COUNT;
    CHECK(task_info(mach_task_self(), TASK_AUDIT_TOKEN, (task_info_t)&token, &count) ==
          KERN_SUCCESS);
    return token;
}

static void expect_code(const char *name, const audit_token_t *token, vspk_code_check expected) {
    char why[256];
    memset(why, 'Z', sizeof why);
    const vspk_code_check result =
        vspk_requirement_check(directory, getuid(), token, why, sizeof why);
    cases++;
    if (result != expected) {
        fprintf(stderr, "%s: result %d, expected %d\n", name, (int)result, (int)expected);
        exit(1);
    }
    if (result == VSPK_CODE_ACCEPTED) return;
    CHECK(memchr(why, 0, sizeof why) != NULL);
    CHECK(why[0] != 0 && why[0] != 'Z');
}

// Requirements that fit this process, from its signature.
static void own_requirements(char *identifier, char *cdhash, size_t size) {
    SecCodeRef code = NULL;
    CFDictionaryRef information = NULL;
    char text[512];
    CHECK(SecCodeCopySelf(kSecCSDefaultFlags, &code) == errSecSuccess);
    // The function accepts a SecCodeRef too, and then describes the running architecture.
    CHECK(SecCodeCopySigningInformation((SecStaticCodeRef)(uintptr_t)code, kSecCSDefaultFlags,
                                        &information) == errSecSuccess);
    CFStringRef name = (CFStringRef)CFDictionaryGetValue(information, kSecCodeInfoIdentifier);
    CFDataRef hash = (CFDataRef)CFDictionaryGetValue(information, kSecCodeInfoUnique);
    CHECK(name != NULL && hash != NULL);  // otherwise the test itself is not signed
    CHECK(CFStringGetCString(name, text, sizeof text, kCFStringEncodingUTF8));
    CHECK(snprintf(identifier, size, "identifier \"%s\"", text) < (int)size);
    CHECK(CFDataGetLength(hash) == 20);
    for (CFIndex i = 0; i < 20; i++)
        snprintf(text + 2 * i, 3, "%02x", CFDataGetBytePtr(hash)[i]);
    CHECK(snprintf(cdhash, size, "cdhash H\"%s\"", text) < (int)size);
    CFRelease(information);
    CFRelease(code);
}

static void test_own_code(void) {
    char identifier[1024], cdhash[1024], list[2048];
    const audit_token_t token = own_token();
    own_requirements(identifier, cdhash, sizeof identifier);

    reset_with(identifier);
    expect_code("own identifier", &token, VSPK_CODE_ACCEPTED);
    reset_with(cdhash);
    expect_code("own cdhash", &token, VSPK_CODE_ACCEPTED);
    // As in development builds: one hash per architecture and program.
    snprintf(list, sizeof list, "cdhash H\"0123456789012345678901234567890123456789\"\n or %s\n",
             cdhash);
    reset_with(list);
    expect_code("own cdhash in a list", &token, VSPK_CODE_ACCEPTED);
    reset_with(not_other_code);
    expect_code("anything but another identifier", &token, VSPK_CODE_ACCEPTED);

    reset_with(other_code);
    expect_code("another identifier", &token, VSPK_CODE_REJECTED);
    reset_with("cdhash H\"0123456789012345678901234567890123456789\"");
    expect_code("another cdhash", &token, VSPK_CODE_REJECTED);
    reset_with("anchor apple");
    expect_code("Apple's code", &token, VSPK_CODE_REJECTED);

    // The file is read at every attach.
    reset_with(identifier);
    expect_code("before a change", &token, VSPK_CODE_ACCEPTED);
    write_file(file, other_code, strlen(other_code));
    expect_code("after a change", &token, VSPK_CODE_REJECTED);
}

static void test_unusable_requirement(void) {
    const audit_token_t token = own_token();
    reset();
    expect_code("no file", &token, VSPK_CODE_NO_REQUIREMENT);
    reset_with("nonsense");
    expect_code("no requirement in the file", &token, VSPK_CODE_NO_REQUIREMENT);
    reset_with(not_other_code);
    CHECK(chmod(file, 0666) == 0);
    expect_code("file writable by others", &token, VSPK_CODE_NO_REQUIREMENT);
    reset_with(not_other_code);
    CHECK(chmod(directory, 0777) == 0);
    expect_code("directory writable by others", &token, VSPK_CODE_NO_REQUIREMENT);
}

static void test_false_tokens(void) {
    const audit_token_t good = own_token();
    reset_with(not_other_code);
    expect_code("true token", &good, VSPK_CODE_ACCEPTED);
    // val[5] is the process ID, val[7] its version (bsm/libbsm.h: audit_token_to_pidversion).
    audit_token_t token = good;
    token.val[7]++;
    expect_code("next pidversion", &token, VSPK_CODE_REJECTED);
    token = good;
    token.val[7]--;
    expect_code("previous pidversion", &token, VSPK_CODE_REJECTED);
    token = good;
    token.val[7] = 0;
    expect_code("no pidversion", &token, VSPK_CODE_REJECTED);
    token = good;
    token.val[5] = (unsigned)getppid();
    expect_code("another process with this pidversion", &token, VSPK_CODE_REJECTED);
    memset(&token, 0, sizeof token);
    expect_code("empty token", &token, VSPK_CODE_REJECTED);
    memset(&token, 0xFF, sizeof token);
    expect_code("token of ones", &token, VSPK_CODE_REJECTED);
}

typedef struct {
    pid_t pid;
    int to_child, from_child;
    audit_token_t token;
} child;

// A copy of this process that sends its token, then waits for a byte: 'x' to run /bin/cat in the
// same process, the end of input to exit.
static child start_child(void) {
    child c;
    int in[2], out[2];
    CHECK(pipe(in) == 0 && pipe(out) == 0);
    CHECK(fcntl(in[1], F_SETFD, FD_CLOEXEC) == 0 && fcntl(out[1], F_SETFD, FD_CLOEXEC) == 0);
    c.pid = fork();
    CHECK(c.pid >= 0);
    if (c.pid == 0) {
        char command = 0;
        close(in[1]);
        close(out[0]);
        const audit_token_t token = own_token();
        if (write(out[1], &token, sizeof token) != (ssize_t)sizeof token) _exit(1);
        if (read(in[0], &command, 1) == 1 && command == 'x') {
            if (dup2(in[0], STDIN_FILENO) < 0) _exit(1);
            execl("/bin/cat", "cat", (char *)NULL);
            _exit(1);
        }
        _exit(0);
    }
    CHECK(close(in[0]) == 0 && close(out[1]) == 0);
    c.to_child = in[1];
    c.from_child = out[0];
    CHECK(read(c.from_child, &c.token, sizeof c.token) == (ssize_t)sizeof c.token);
    return c;
}

static void end_child(const child *c) {
    int status = 0;
    CHECK(close(c->to_child) == 0);
    CHECK(waitpid(c->pid, &status, 0) == c->pid);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    CHECK(close(c->from_child) == 0);
}

static void test_other_processes(void) {
    reset_with(not_other_code);
    child c = start_child();
    expect_code("running child", &c.token, VSPK_CODE_ACCEPTED);
    end_child(&c);
    expect_code("child that has exited", &c.token, VSPK_CODE_REJECTED);

    // /bin/cat fits the requirement as well, but it is not what asked.
    c = start_child();
    expect_code("child before exec", &c.token, VSPK_CODE_ACCEPTED);
    char byte = 'x';
    CHECK(write(c.to_child, &byte, 1) == 1);
    CHECK(read(c.from_child, &byte, 1) == 0);  // closed by the exec
    CHECK(kill(c.pid, 0) == 0);
    expect_code("child after exec", &c.token, VSPK_CODE_REJECTED);
    end_child(&c);
}

int main(void) {
    char pattern[PATH_MAX];
    const char *temporary = getenv("TMPDIR");
    CHECK(snprintf(pattern, sizeof pattern, "%s/vspk-requirement.XXXXXX",
                   temporary ? temporary : "/tmp") < (int)sizeof pattern);
    CHECK(mkdtemp(pattern) != NULL);
    CHECK(realpath(pattern, base) != NULL);
    CHECK(snprintf(directory, sizeof directory, "%s/etc", base) < (int)sizeof directory);
    CHECK(snprintf(file, sizeof file, "%s/etc/%s", base, VSPK_REQUIREMENT_FILE) <
          (int)sizeof file);
    CHECK(snprintf(other, sizeof other, "%s/other", base) < (int)sizeof other);
    alarm(25);  // whatever hangs ends the test

    test_modes();
    test_owner();
    test_missing();
    test_kinds();
    test_content();
    test_access_control_lists();
    test_short_reason();
    test_own_code();
    test_unusable_requirement();
    test_false_tokens();
    test_other_processes();

    run((const char *const[]){"/bin/rm", "-rf", base, NULL});
    printf("requirement_test: %u cases\n", cases);
    return 0;
}
