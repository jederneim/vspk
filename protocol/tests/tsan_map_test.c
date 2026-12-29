// SPDX-License-Identifier: BSL-1.0
//
// Threads map and unmap shared memory while others allocate and free, for some seconds. Without tsan_map.c
// ThreadSanitizer crashes in this within a second (F-126).
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <time.h>

#include "check.h"

#define SIZE (65 * 16384ul)  // about that of the shared memory

static mach_port_t entry;
static atomic_bool quit;
static atomic_long mapped;

static void *map(void *unused) {
    (void)unused;
    while (!atomic_load(&quit)) {
        mach_vm_address_t address = 0;
        CHECK(mach_vm_map(mach_task_self(), &address, SIZE, 0, VM_FLAGS_ANYWHERE, entry, 0, 0,
                          VM_PROT_READ | VM_PROT_WRITE, VM_PROT_READ | VM_PROT_WRITE,
                          VM_INHERIT_NONE) == KERN_SUCCESS);
        CHECK(*(volatile int *)address == 0);
        CHECK(mach_vm_deallocate(mach_task_self(), address, SIZE) == KERN_SUCCESS);
        atomic_fetch_add(&mapped, 1);
    }
    return NULL;
}

static void *allocate(void *number) {
    unsigned seed = (unsigned)(uintptr_t)number;
    while (!atomic_load(&quit)) {
        const size_t size = 65536 + (size_t)rand_r(&seed) % 900000;
        volatile char *const memory = malloc(size);
        CHECK(memory);
        memory[0] = memory[size - 1] = 1;
        free((void *)memory);
    }
    return NULL;
}

int main(void) {
    mach_vm_address_t address = 0;
    mach_vm_size_t size = SIZE;
    CHECK(mach_vm_allocate(mach_task_self(), &address, SIZE, VM_FLAGS_ANYWHERE) == KERN_SUCCESS);
    CHECK(mach_make_memory_entry_64(mach_task_self(), &size, address,
                                    MAP_MEM_VM_SHARE | VM_PROT_READ | VM_PROT_WRITE, &entry,
                                    MACH_PORT_NULL) == KERN_SUCCESS && size >= SIZE);
    pthread_t threads[4];
    for (uintptr_t i = 0; i < 4; i++)
        CHECK(pthread_create(&threads[i], NULL, i < 2 ? map : allocate, (void *)i) == 0);
    const struct timespec time = {5, 0};
    nanosleep(&time, NULL);
    atomic_store(&quit, true);
    for (int i = 0; i < 4; i++) CHECK(pthread_join(threads[i], NULL) == 0);
    printf("mapped %ld times\n", atomic_load(&mapped));
    return 0;
}
