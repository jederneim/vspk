// SPDX-License-Identifier: BSL-1.0
#include "requirement.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/acl.h>
#include <sys/stat.h>
#include <unistd.h>

enum { MAX_REQUIREMENT = 4096 };

// Works on the open file, so that what is checked is what is read.
static bool only_owner_writes(int fd, uid_t owner, mode_t type) {
    struct stat st;
    if (fstat(fd, &st) != 0 || (st.st_mode & S_IFMT) != type || st.st_uid != owner ||
        (st.st_mode & (S_IWGRP | S_IWOTH)))
        return false;
    // Any list is refused, without looking at what it allows.
    errno = 0;
    acl_t acl = acl_get_fd_np(fd, ACL_TYPE_EXTENDED);
    if (acl) {
        acl_free(acl);
        return false;
    }
    return errno == ENOENT;
}

SecRequirementRef vspk_requirement_copy(const char *directory, uid_t owner, char *why,
                                        size_t size) {
    char text[MAX_REQUIREMENT + 1];
    ssize_t length = -1;
    const char *problem = NULL;

    const int dir = open(directory, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    // O_NONBLOCK: opening a named pipe must not wait.
    const int file =
        dir < 0 ? -1
                : openat(dir, VSPK_REQUIREMENT_FILE, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (file < 0)
        problem = "cannot be opened";
    else if (!only_owner_writes(dir, owner, S_IFDIR))
        problem = "is in an unsafe directory";
    else if (!only_owner_writes(file, owner, S_IFREG))
        problem = "is not safe from changes by others";
    else if ((length = read(file, text, sizeof text)) <= 0 || length > MAX_REQUIREMENT)
        problem = "is empty, too long or unreadable";
    else if (memchr(text, 0, (size_t)length))
        problem = "contains a null byte";  // the parser would ignore the rest
    if (file >= 0) close(file);
    if (dir >= 0) close(dir);
    if (problem) {
        snprintf(why, size, "%s %s", VSPK_REQUIREMENT_FILE, problem);
        return NULL;
    }

    SecRequirementRef requirement = NULL;
    OSStatus error = errSecParam;
    CFStringRef string = CFStringCreateWithBytes(NULL, (const UInt8 *)text, length,
                                                 kCFStringEncodingUTF8, false);
    if (string) {
        error = SecRequirementCreateWithString(string, kSecCSDefaultFlags, &requirement);
        CFRelease(string);
    }
    if (error != errSecSuccess || !requirement) {
        snprintf(why, size, "%s is not a code requirement (%d)", VSPK_REQUIREMENT_FILE, (int)error);
        return NULL;
    }
    return requirement;
}

vspk_code_check vspk_requirement_check(const char *directory, uid_t owner,
                                       const audit_token_t *token, char *why, size_t size) {
    SecRequirementRef requirement = vspk_requirement_copy(directory, owner, why, size);
    if (!requirement) return VSPK_CODE_NO_REQUIREMENT;

    OSStatus error = errSecAllocate;
    SecCodeRef code = NULL;
    CFDataRef data = CFDataCreate(NULL, (const UInt8 *)token, sizeof *token);
    const void *keys[] = {kSecGuestAttributeAudit};
    const void *values[] = {data};
    CFDictionaryRef attributes =
        data ? CFDictionaryCreate(NULL, keys, values, 1, &kCFTypeDictionaryKeyCallBacks,
                                  &kCFTypeDictionaryValueCallBacks)
             : NULL;
    if (attributes) error = SecCodeCopyGuestWithAttributes(NULL, attributes, kSecCSDefaultFlags, &code);
    if (error == errSecSuccess && !code) error = errSecParam;
    if (error == errSecSuccess) error = SecCodeCheckValidity(code, kSecCSDefaultFlags, requirement);
    if (code) CFRelease(code);
    if (attributes) CFRelease(attributes);
    if (data) CFRelease(data);
    CFRelease(requirement);

    if (error != errSecSuccess) {
        snprintf(why, size, "code check: %d", (int)error);
        return VSPK_CODE_REJECTED;
    }
    return VSPK_CODE_ACCEPTED;
}
