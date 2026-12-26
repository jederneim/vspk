// SPDX-License-Identifier: BSL-1.0
//
// Runs the code check (requirement.h) in a process of its own, with a time limit. The check reads
// the client's files, so a hostile client can make it wait for ever, for example with a named pipe
// in place of its executable. A thread that hangs there could not be stopped; a process can.

#ifndef VSPK_BROKER_CHECKER_H
#define VSPK_BROKER_CHECKER_H

#include <mach/message.h>
#include <stddef.h>
#include <sys/types.h>

#include "policy.h"

#define VSPK_CHECK_SECONDS 2

// Blocks for at most about VSPK_CHECK_SECONDS. The result is
// VSPK_CODE_UNFINISHED if the check did not finish.
vspk_code_check vspk_checker_run(const char *directory, uid_t owner, const audit_token_t *token,
                                 char *why, size_t size);

// The other end. Every program that uses vspk_checker_run calls this first in main(). It returns
// if the process is not a checker, else it carries out the check and exits.
void vspk_checker_main(int argc, char **argv);

#endif
