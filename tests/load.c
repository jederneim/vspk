// SPDX-License-Identifier: BSL-1.0
//
// Keeps processors busy for the tests under load. Always ends by itself: after the given time, or
// when the script that started it is gone.

#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAX_THREADS 64
#define MAX_SECONDS 900
#define MEMORY      (4u << 20)  // per thread, so that the caches are contended too

static void *work(void *unused) {
    (void)unused;
    unsigned char *memory = malloc(MEMORY);
    if (!memory) return NULL;
    memset(memory, 1, MEMORY);
    volatile unsigned sum = 0;
    for (;;)
        for (size_t i = 0; i < MEMORY; i += 64) sum += ++memory[i];
    return NULL;
}

static long number(const char *text, long high) {
    char *end = NULL;
    const long value = strtol(text, &end, 10);
    return end == text || *end || value < 1 || value > high ? 0 : value;
}

int main(int argc, char **argv) {
    const long threads = argc == 3 ? number(argv[1], MAX_THREADS) : 0;
    const long seconds = argc == 3 ? number(argv[2], MAX_SECONDS) : 0;
    if (!threads || !seconds) {
        fprintf(stderr, "usage: vspk-load THREADS SECONDS (at most %d and %d)\n", MAX_THREADS,
                MAX_SECONDS);
        return 2;
    }
    const pid_t parent = getppid();
    alarm((unsigned)seconds + 5);  // whatever happens
    for (long i = 0; i < threads; i++) {
        pthread_t thread;
        if (pthread_create(&thread, NULL, work, NULL)) return 1;
    }
    for (long i = 0; i < seconds * 2 && getppid() == parent; i++) usleep(500000);
    return 0;
}
