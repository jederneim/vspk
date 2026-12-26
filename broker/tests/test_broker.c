// SPDX-License-Identifier: BSL-1.0
//
// The real server under another service name, without root and launchd.
//
//   test_broker SERVICE DIRECTORY AUDIO_USER
//
// Whoever runs it owns router.req in DIRECTORY and may attach as the driver if AUDIO_USER says
// so. For every line on standard input it prints how many port rights the process holds; it ends
// at the end of input.

#include <mach/mach.h>
#include <pthread.h>
#include <servers/bootstrap.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "checker.h"
#include "server.h"

static unsigned long count_rights(void) {
    mach_port_name_array_t names = NULL;
    mach_port_type_array_t types = NULL;
    mach_msg_type_number_t name_count = 0, type_count = 0;
    unsigned long total = 0;
    if (mach_port_names(mach_task_self(), &names, &name_count, &types, &type_count) != KERN_SUCCESS)
        return 0;
    for (mach_msg_type_number_t i = 0; i < name_count; i++) {
        static const mach_port_right_t rights[] = {
            MACH_PORT_RIGHT_SEND, MACH_PORT_RIGHT_RECEIVE, MACH_PORT_RIGHT_SEND_ONCE,
            MACH_PORT_RIGHT_PORT_SET, MACH_PORT_RIGHT_DEAD_NAME};
        // The task's own port gains references by being used.
        if (names[i] == mach_task_self()) continue;
        for (size_t r = 0; r < sizeof rights / sizeof *rights; r++) {
            mach_port_urefs_t references = 0;
            if (mach_port_get_refs(mach_task_self(), names[i], rights[r], &references) ==
                KERN_SUCCESS)
                total += references;
        }
    }
    vm_deallocate(mach_task_self(), (vm_address_t)names, name_count * sizeof *names);
    vm_deallocate(mach_task_self(), (vm_address_t)types, type_count * sizeof *types);
    return total;
}

static void *answer_input(void *unused) {
    char line[16];
    (void)unused;
    while (fgets(line, sizeof line, stdin)) {
        printf("rights %lu\n", count_rights());
        fflush(stdout);
    }
    exit(0);
}

int main(int argc, char **argv) {
    mach_port_t service = MACH_PORT_NULL;
    pthread_t thread;
    vspk_checker_main(argc, argv);
    if (argc != 4) return 2;
    const kern_return_t kr = bootstrap_check_in(bootstrap_port, argv[1], &service);
    if (kr != KERN_SUCCESS || pthread_create(&thread, NULL, answer_input, NULL) != 0) {
        fprintf(stderr, "cannot check in: %d\n", kr);
        return 1;
    }
    const vspk_server_options options = {
        .service = service, .directory = argv[2], .owner = getuid(), .audio_user = argv[3]};
    return vspk_server_run(&options);
}
