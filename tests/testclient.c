// SPDX-License-Identifier: BSL-1.0
//
// Test client for the broker: attaches in any role, then carries out actions in order. The
// development requirement admits it as router and monitor.

#include <math.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "testclient.h"
#include "vspk/client.h"

enum { TIMEOUT_MS = 5000, EXIT_FAILED = 1, EXIT_USAGE = 2, EXIT_REFUSED = 3 };

static const char usage_text[] =
    "usage: vspk-testclient [--service NAME] ROLE [ACTION...]\n"
    "       vspk-testclient [--service NAME] raw ROLE_NUMBER PROTOCOL_VERSION\n"
    "       vspk-testclient [--service NAME] abuse\n"
    "       vspk-testclient [--service NAME] trap PATH\n"
    "trap puts a named pipe in place of PATH, its own executable, and attaches as a monitor.\n"
    "ROLE is driver, router or monitor. Actions, in order, after attaching:\n"
    "  show                 print the attached clients and the configuration\n"
    "  config RATE[,RATE..] publish a configuration (router); the first rate is the output's\n"
    "  bad-config           publish one that must not be accepted (router)\n"
    "  unconfigure          publish that no output is configured (router)\n"
    "  notify               send a notification\n"
    "  wait-notify SECONDS  fail unless one arrives in time\n"
    "  no-notify SECONDS    fail if one arrives\n"
    "  drain                discard the notifications that have arrived\n"
    "  write                write to the memory, and try to get a writable view of it\n"
    "  hold SECONDS         stay attached\n"
    "  reattach SECONDS     wait for the broker's death, fail unless attached again in time\n"
    "  crash                die by SIGKILL, without cleaning up\n"
    "  driver               print what the driver has published\n"
    "  wait-driver SECONDS  fail unless a driver is attached in time\n"
    "  wait-start SECONDS   fail unless IO on the virtual device starts anew in time\n"
    "  record SECONDS FILE  record the ring to a WAV file (8 channels, float)\n"
    "  follow SECONDS       publish every rate the driver asks for (router, after config)\n"
    "  clock PPM SECONDS    ask for a clock that is off by PPM (router)\n"
    "  request PPM RATE     ask once for such a clock at a nominal rate (router)\n"
    "  garbage SECONDS      fill the whole memory with garbage (router); it stays there\n"
    "Exit code: 0 success, 1 a check or an attach without an answer failed, 2 usage, 3 refused.\n";

static double seconds_now(void) { return (double)clock_gettime_nsec_np(CLOCK_MONOTONIC) * 1e-9; }

static _Noreturn void usage(void) {
    fputs(usage_text, stderr);
    exit(EXIT_USAGE);
}

static double seconds_argument(const char *text) {
    char *end = NULL;
    const double value = strtod(text ? text : "", &end);
    if (!text || end == text || *end || !(value >= 0 && value <= 3600)) usage();
    return value;
}

static uint32_t number_argument(const char *text) {
    char *end = NULL;
    const unsigned long value = strtoul(text ? text : "", &end, 0);
    if (!text || end == text || *end || value > UINT32_MAX) usage();
    return (uint32_t)value;
}

// ---- Writing

static sigjmp_buf fault_return;
static void on_fault(int signal_number) { siglongjmp(fault_return, signal_number); }

// Stores the value that is there already. Returns 0 or the signal it raised.
static int try_store(uint32_t *p) {
    struct sigaction action, old_bus, old_segv;
    memset(&action, 0, sizeof action);
    action.sa_handler = on_fault;
    sigemptyset(&action.sa_mask);
    sigaction(SIGBUS, &action, &old_bus);
    sigaction(SIGSEGV, &action, &old_segv);
    const int raised = sigsetjmp(fault_return, 1);
    if (raised == 0) vspk_store_u32(p, vspk_load_u32(p));
    sigaction(SIGBUS, &old_bus, NULL);
    sigaction(SIGSEGV, &old_segv, NULL);
    return raised;
}

// Asks for the memory again, now as a writable mapping of the entry the broker gave out.
static kern_return_t map_writable(const char *service_name, uint32_t role, vm_prot_t current,
                                  vm_prot_t maximum) {
    mach_port_t service = MACH_PORT_NULL, port = MACH_PORT_NULL;
    vspk_attach_reply reply;
    memset(&reply, 0, sizeof reply);
    if (bootstrap_look_up(bootstrap_port, service_name, &service) != KERN_SUCCESS ||
        mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port) != KERN_SUCCESS ||
        vspk_client_request(service, role, VSPK_PROTOCOL_VERSION, port, TIMEOUT_MS, &reply) !=
            KERN_SUCCESS ||
        reply.status != 0) {
        puts("FAIL cannot attach a second time");
        exit(EXIT_FAILED);
    }
    mach_vm_address_t address = 0;
    kern_return_t kr = mach_vm_map(mach_task_self(), &address, reply.size_low, 0, VM_FLAGS_ANYWHERE,
                                   reply.memory.name, 0, 0, current, maximum, VM_INHERIT_NONE);
    if (kr == KERN_SUCCESS) mach_vm_deallocate(mach_task_self(), address, reply.size_low);
    // Or through a new entry made from the old one.
    memory_object_size_t size = reply.size_low;
    mach_port_t entry = MACH_PORT_NULL;
    if (kr != KERN_SUCCESS &&
        mach_make_memory_entry_64(mach_task_self(), &size, 0, VM_PROT_READ | VM_PROT_WRITE, &entry,
                                  reply.memory.name) == KERN_SUCCESS) {
        address = 0;
        kr = mach_vm_map(mach_task_self(), &address, size, 0, VM_FLAGS_ANYWHERE, entry, 0, 0,
                         VM_PROT_READ | VM_PROT_WRITE, VM_PROT_READ | VM_PROT_WRITE,
                         VM_INHERIT_NONE);
        if (kr == KERN_SUCCESS) mach_vm_deallocate(mach_task_self(), address, size);
        mach_port_deallocate(mach_task_self(), entry);
    }
    mach_port_mod_refs(mach_task_self(), port, MACH_PORT_RIGHT_RECEIVE, -1);
    mach_port_deallocate(mach_task_self(), reply.memory.name);
    mach_port_deallocate(mach_task_self(), reply.liveness.name);
    mach_port_deallocate(mach_task_self(), service);
    return kr;
}

// Prints "writable" only if the memory shared with the others can be changed.
static bool try_write(const char *service_name, uint32_t role, vspk_attachment *a) {
    const int raised = try_store(&a->shared->ring[0]);
    if (raised) printf("write: signal %d\n", raised);
    else puts("write: succeeded");
    if (role != VSPK_ROLE_MONITOR) return raised == 0;

    const kern_return_t protect =
        mach_vm_protect(mach_task_self(), (mach_vm_address_t)a->shared, a->size, FALSE,
                        VM_PROT_READ | VM_PROT_WRITE);
    const int protect_unix = mprotect(a->shared, a->size, PROT_READ | PROT_WRITE);
    const kern_return_t map = map_writable(service_name, role, VM_PROT_READ | VM_PROT_WRITE,
                                           VM_PROT_READ | VM_PROT_WRITE);
    const kern_return_t map_later =
        map_writable(service_name, role, VM_PROT_READ, VM_PROT_READ | VM_PROT_WRITE);
    printf("mach_vm_protect: %d, mprotect: %d, writable mapping: %d, maximum only: %d\n", protect,
           protect_unix, map, map_later);

    // A private copy may be written; the shared memory must not change with it.
    vspk_attachment other;
    bool isolated = vspk_client_attach(service_name, role, TIMEOUT_MS, &other) == 0;
    if (isolated && mach_vm_protect(mach_task_self(), (mach_vm_address_t)a->shared, a->size, FALSE,
                                    VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY) == KERN_SUCCESS) {
        uint32_t *mine = &a->shared->ring[1];
        const uint32_t before = vspk_load_u32(&other.shared->ring[1]);
        vspk_store_u32(mine, ~before);
        isolated = vspk_load_u32(&other.shared->ring[1]) == before;
        printf("private copy: %s\n", isolated ? "does not reach the shared memory" : "SHARED");
    }
    vspk_client_detach(&other);
    const bool read_only = raised != 0 && protect != KERN_SUCCESS && protect_unix != 0 &&
                           map != KERN_SUCCESS && map_later != KERN_SUCCESS && isolated;
    puts(read_only ? "read-only" : "writable");
    return read_only;
}

// ---- The other actions

static void print_config(const char *name, bool valid, const vspk_config *c) {
    printf("%s=", name);
    if (!valid) printf("none");
    else if (!c->configured) printf("unconfigured");
    else
        for (uint32_t i = 0; i < c->rate_count; i++) printf("%s%u", i ? "," : "", c->rates[i]);
    if (valid && c->configured) printf("@%u", c->output_rate);
    putchar('\n');
}

static void show(const vspk_shared *s) {
    vspk_config config, saved;
    const uint64_t driver = vspk_load_u64(&s->broker.driver);
    const uint64_t router = vspk_load_u64(&s->broker.router);
    printf("driver=%d generation %u\n", vspk_client_pid(driver), vspk_client_generation(driver));
    printf("router=%d generation %u\n", vspk_client_pid(router), vspk_client_generation(router));
    printf("monitors=%u\n", vspk_load_u32(&s->broker.monitor_count));
    print_config("config", vspk_config_load(s, &config), &config);
    print_config("saved", vspk_saved_config_load(s, &saved), &saved);
}

static void parse_rates(const char *text, vspk_config *c) {
    memset(c, 0, sizeof *c);
    c->configured = 1;
    c->latency_frames = 100;
    char *end = NULL;
    do {
        if (c->rate_count == VSPK_MAX_RATES) usage();
        c->rates[c->rate_count++] = (uint32_t)strtoul(text ? text : "", &end, 10);
        if (end == text || (*end && *end != ',')) usage();
        text = end + 1;
    } while (*end);
    c->output_rate = c->rates[0];
}

static bool wait_driver(const vspk_shared *s, double limit) {
    const double start = seconds_now();
    while (vspk_load_u64(&s->broker.driver) == 0) {
        if (seconds_now() - start > limit) {
            puts("no driver");
            return false;
        }
        usleep(5000);
    }
    printf("driver attached after %.0f ms\n", (seconds_now() - start) * 1000);
    return true;
}

// Does what a router does whose output takes every rate.
static void follow(const vspk_attachment *a, vspk_record_writer *writer, vspk_config *config,
                   double seconds) {
    const double start = seconds_now();
    uint64_t seen = vspk_load_u64(&a->shared->driver.rate_request);
    while (seconds_now() - start < seconds) {
        vspk_client_wait(a, 100);
        const uint64_t request = vspk_load_u64(&a->shared->driver.rate_request);
        if (request == seen) continue;
        seen = request;
        config->output_rate = vspk_rate_request_rate(request);
        printf("asked for %u Hz\n", config->output_rate);
        vspk_config_store(a->shared, writer, config);
        vspk_client_notify(a);
    }
}

// Waits for the broker's death, then attaches again. The time counts from the death. A second
// attachment of this process must hear of it too.
static bool reattach(const char *service_name, uint32_t role, vspk_attachment *a, double limit) {
    vspk_client_event event;
    vspk_attachment second;
    if (vspk_client_attach(service_name, VSPK_ROLE_MONITOR, TIMEOUT_MS, &second) != 0) {
        puts("no second attachment");
        return false;
    }
    puts("waiting");
    do event = vspk_client_wait(a, 60000);
    while (event == VSPK_EVENT_NOTIFY);
    if (event != VSPK_EVENT_BROKER_GONE) {
        puts("the broker did not die within 60 s");
        return false;
    }
    const double start = seconds_now();
    vspk_client_detach(a);
    const bool both = vspk_client_wait(&second, 1000) == VSPK_EVENT_BROKER_GONE;
    vspk_client_detach(&second);
    if (!both) {
        puts("the second attachment does not hear of the broker's death");
        return false;
    }
    puts("broker gone");
    int attempts = 0;
    int32_t status;
    do {
        if (attempts++) usleep(50000);
        status = vspk_client_attach(service_name, role, TIMEOUT_MS, a);
    } while (status != 0 && seconds_now() - start < limit);
    if (status != 0) {
        printf("not attached again: 0x%x (%s)\n", (unsigned)status, vspk_status_string(status));
        return false;
    }
    const double taken = seconds_now() - start;
    printf("attached again after %.3f s, %d attempts\n", taken, attempts);
    return taken <= limit;
}

static int print_status(int32_t status, uint32_t broker_version) {
    printf("status 0x%x (%s), broker protocol %u\n", (unsigned)status, vspk_status_string(status),
           broker_version);
    // Without an answer the version is unknown.
    return status == 0 ? 0 : broker_version ? EXIT_REFUSED : EXIT_FAILED;
}

static int raw_request(const char *service_name, uint32_t role, uint32_t version) {
    mach_port_t service = MACH_PORT_NULL, port = MACH_PORT_NULL;
    vspk_attach_reply reply;
    memset(&reply, 0, sizeof reply);
    kern_return_t kr = bootstrap_look_up(bootstrap_port, service_name, &service);
    if (kr == KERN_SUCCESS)
        kr = mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port);
    if (kr == KERN_SUCCESS)
        kr = vspk_client_request(service, role, version, port, TIMEOUT_MS, &reply);
    return print_status(kr == KERN_SUCCESS ? reply.status : kr, reply.protocol_version);
}

int main(int argc, char **argv) {
    const char *service_name = VSPK_BROKER_SERVICE;
    setvbuf(stdout, NULL, _IOLBF, 0);  // scripts wait for lines
    argv++;
    argc--;
    if (argc >= 2 && !strcmp(argv[0], "--service")) {
        service_name = argv[1];
        argv += 2;
    }
    if (!argv[0]) usage();
    if (!strcmp(argv[0], "abuse")) return vspk_abuse_broker(service_name) ? EXIT_FAILED : 0;
    if (!strcmp(argv[0], "trap")) {
        // Whoever opens it to check this client's code waits for a writer that never comes.
        if (!argv[1] || unlink(argv[1]) != 0 || mkfifo(argv[1], 0755) != 0) usage();
        return raw_request(service_name, VSPK_ROLE_MONITOR, VSPK_PROTOCOL_VERSION);
    }
    if (!strcmp(argv[0], "raw")) {
        const uint32_t raw_role = number_argument(argv[1]);
        return raw_request(service_name, raw_role, number_argument(argv[2]));
    }
    const uint32_t role = !strcmp(argv[0], "driver")    ? VSPK_ROLE_DRIVER
                          : !strcmp(argv[0], "router")  ? VSPK_ROLE_ROUTER
                          : !strcmp(argv[0], "monitor") ? VSPK_ROLE_MONITOR
                                                        : 0;
    if (!role) usage();
    argv++;

    vspk_attachment a;
    const int32_t status = vspk_client_attach(service_name, role, TIMEOUT_MS, &a);
    const int refused = print_status(status, a.broker_version);
    if (refused) return refused;

    vspk_record_writer writer;
    vspk_record_writer_init(&writer, clock_gettime_nsec_np(CLOCK_UPTIME_RAW));
    bool ok = true;
    uint64_t last_start = 0;
    vspk_config published = {0};
    for (; ok && *argv; argv++) {
        const char *action = *argv;
        vspk_config config;
        memset(&config, 0, sizeof config);
        const bool acts_as_router = !strcmp(action, "follow") || !strcmp(action, "clock") ||
                                    !strcmp(action, "request") || !strcmp(action, "garbage");
        if (acts_as_router && role != VSPK_ROLE_ROUTER) usage();
        const bool stores = !strcmp(action, "config") || !strcmp(action, "bad-config") ||
                            !strcmp(action, "unconfigure");
        if (stores && role != VSPK_ROLE_ROUTER) usage();
        if (!strcmp(action, "show")) {
            show(a.shared);
        } else if (stores) {
            if (!strcmp(action, "config")) parse_rates(*++argv, &config);
            if (!strcmp(action, "bad-config")) {
                config.configured = 1;
                config.rate_count = 1;
                config.rates[0] = config.output_rate = VSPK_MAX_RATE + 1;
            }
            vspk_config_store(a.shared, &writer, &config);
            published = config;
        } else if (!strcmp(action, "driver")) {
            vspk_show_driver(a.shared);
        } else if (!strcmp(action, "wait-driver")) {
            ok = wait_driver(a.shared, seconds_argument(*++argv));
        } else if (!strcmp(action, "wait-start")) {
            ok = vspk_wait_start(a.shared, &last_start, seconds_argument(*++argv));
        } else if (!strcmp(action, "record")) {
            const double seconds = seconds_argument(*++argv);
            if (!*++argv) usage();
            ok = vspk_record(a.shared, seconds, *argv);
        } else if (!strcmp(action, "follow")) {
            if (!published.configured) usage();
            follow(&a, &writer, &published, seconds_argument(*++argv));
        } else if (!strcmp(action, "clock")) {
            char *end = NULL;
            const double ppm = strtod(*++argv ? *argv : "", &end);
            if (!*argv || end == *argv || *end) usage();
            ok = vspk_drive_clock(a.shared, ppm, seconds_argument(*++argv));
        } else if (!strcmp(action, "request")) {
            char *end = NULL;
            const double ppm = strtod(*++argv ? *argv : "", &end);
            if (!*argv || end == *argv || *end || !*++argv) usage();
            vspk_request_clock(a.shared, number_argument(*argv), ppm);
        } else if (!strcmp(action, "garbage")) {
            vspk_write_garbage(&a, seconds_argument(*++argv));
        } else if (!strcmp(action, "notify")) {
            ok = vspk_client_notify(&a) == KERN_SUCCESS;
        } else if (!strcmp(action, "wait-notify") || !strcmp(action, "no-notify")) {
            const bool wanted = !strcmp(action, "wait-notify");
            const uint32_t limit = (uint32_t)lround(seconds_argument(*++argv) * 1000);
            const bool got = vspk_client_wait(&a, limit) == VSPK_EVENT_NOTIFY;
            puts(got ? "notified" : "not notified");
            ok = got == wanted;
        } else if (!strcmp(action, "drain")) {
            while (vspk_client_wait(&a, 0) == VSPK_EVENT_NOTIFY) continue;
        } else if (!strcmp(action, "write")) {
            ok = try_write(service_name, role, &a);
        } else if (!strcmp(action, "hold")) {
            usleep((useconds_t)(seconds_argument(*++argv) * 1e6));
        } else if (!strcmp(action, "reattach")) {
            ok = reattach(service_name, role, &a, seconds_argument(*++argv));
        } else if (!strcmp(action, "crash")) {
            puts("crashing");
            fflush(stdout);
            kill(getpid(), SIGKILL);
        } else {
            usage();
        }
    }
    vspk_client_detach(&a);
    if (!ok) puts("failed");
    return ok ? 0 : EXIT_FAILED;
}
