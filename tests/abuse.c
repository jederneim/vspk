// SPDX-License-Identifier: BSL-1.0
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "testclient.h"
#include "vspk/client.h"

enum { TIMEOUT_MS = 5000, SILENCE_MS = 200 };

static const char *service_name;
static mach_port_t service;
static int failures;

static void report(bool ok, const char *what) {
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    failures += !ok;
}

static mach_port_t new_port(void) {
    mach_port_t port = MACH_PORT_NULL;
    if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port) != KERN_SUCCESS) {
        puts("FAIL cannot allocate a port");
        exit(1);
    }
    return port;
}
static void drop_port(mach_port_t port) {
    mach_port_mod_refs(mach_task_self(), port, MACH_PORT_RIGHT_RECEIVE, -1);
}

// Results besides a status from the broker
enum { DESTROYED = -1, SILENCE = -2, NOT_SENT = -3 };

typedef union {
    mach_msg_header_t header;
    vspk_attach_request attach;
    vspk_notify notify;
    mach_dead_name_notification_t dead_name;
    char bytes[8192];
} any_message;

// A correct request, for the cases to spoil.
static void make_request(any_message *m, uint32_t role, mach_port_t client_port) {
    memset(m, 0, sizeof *m);
    m->header.msgh_bits = MACH_MSGH_BITS_SET(MACH_MSG_TYPE_COPY_SEND, MACH_MSG_TYPE_MAKE_SEND_ONCE,
                                             0, MACH_MSGH_BITS_COMPLEX);
    m->header.msgh_size = sizeof m->attach;
    m->header.msgh_id = VSPK_MSG_ATTACH;
    m->attach.body.msgh_descriptor_count = 1;
    m->attach.client_port.name = client_port;
    m->attach.client_port.disposition = MACH_MSG_TYPE_MAKE_SEND;
    m->attach.client_port.type = MACH_MSG_PORT_DESCRIPTOR;
    m->attach.role = role;
    m->attach.protocol_version = VSPK_PROTOCOL_VERSION;
}

// Sends the message with a reply port and says what came back. `wait_ms` limits the silence.
static int32_t send_it(any_message *m, uint32_t wait_ms) {
    union {
        mach_msg_header_t header;
        vspk_attach_reply reply;
        char bytes[1024];
    } in;
    const mach_port_t reply_port = new_port();
    m->header.msgh_remote_port = service;
    if (MACH_MSGH_BITS_LOCAL(m->header.msgh_bits)) m->header.msgh_local_port = reply_port;
    int32_t result = SILENCE;
    kern_return_t kr = mach_msg(&m->header, MACH_SEND_MSG | MACH_SEND_TIMEOUT, m->header.msgh_size,
                                0, MACH_PORT_NULL, TIMEOUT_MS, MACH_PORT_NULL);
    if (kr != KERN_SUCCESS) {
        printf("     mach_msg: 0x%x\n", kr);
        result = NOT_SENT;
    } else {
        kr = mach_msg(&in.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof in, reply_port,
                      wait_ms, MACH_PORT_NULL);
        if (kr == KERN_SUCCESS) {
            result = in.header.msgh_id == VSPK_MSG_ATTACH_REPLY ? in.reply.status : DESTROYED;
            mach_msg_destroy(&in.header);
        }
    }
    drop_port(reply_port);
    return result;
}

// Attaches as router and leaves again: the broker serves requests and the router's place is free.
static bool alive(void) {
    vspk_attachment a;
    const int32_t status = vspk_client_attach(service_name, VSPK_ROLE_ROUTER, TIMEOUT_MS, &a);
    if (status == 0) vspk_client_detach(&a);
    else printf("     router: 0x%x (%s)\n", (unsigned)status, vspk_status_string(status));
    return status == 0;
}

static void expect(any_message *m, int32_t wanted, const char *what) {
    const int32_t got = send_it(m, wanted == SILENCE ? SILENCE_MS : TIMEOUT_MS);
    if (got != wanted) printf("     got %d instead of %d\n", got, wanted);
    report(got == wanted && alive(), what);
}

static void malformed_requests(void) {
    any_message m;
    mach_port_t port = new_port();

    make_request(&m, VSPK_ROLE_ROUTER, port);
    m.header.msgh_size += 4;
    expect(&m, DESTROYED, "a request that is too long");
    make_request(&m, VSPK_ROLE_ROUTER, port);
    m.header.msgh_size -= 4;
    expect(&m, DESTROYED, "a request that is too short");
    make_request(&m, VSPK_ROLE_ROUTER, port);
    m.header.msgh_size = 24;
    m.header.msgh_bits &= ~MACH_MSGH_BITS_COMPLEX;
    expect(&m, DESTROYED, "a request that is only a header");
    make_request(&m, VSPK_ROLE_ROUTER, port);
    m.header.msgh_bits &= ~MACH_MSGH_BITS_COMPLEX;
    expect(&m, DESTROYED, "a request whose port is only a number");
    make_request(&m, VSPK_ROLE_ROUTER, port);
    m.attach.body.msgh_descriptor_count = 0;
    expect(&m, DESTROYED, "a request without descriptors");

    // Memory instead of the port, in a message of the right size.
    static char data[1 << 20];
    make_request(&m, VSPK_ROLE_ROUTER, MACH_PORT_NULL);
    mach_msg_ool_descriptor_t *ool = (mach_msg_ool_descriptor_t *)(void *)&m.attach.client_port;
    memset(ool, 0, sizeof *ool);
    ool->address = data;
    ool->size = sizeof data;
    ool->copy = MACH_MSG_VIRTUAL_COPY;
    ool->type = MACH_MSG_OOL_DESCRIPTOR;
    expect(&m, DESTROYED, "a request with memory instead of a port");

    make_request(&m, VSPK_ROLE_ROUTER, port);
    m.header.msgh_size = sizeof m.bytes;
    expect(&m, DESTROYED, "a request larger than the broker's buffer");

    make_request(&m, VSPK_ROLE_ROUTER, port);
    m.header.msgh_bits =
        MACH_MSGH_BITS_SET(MACH_MSG_TYPE_COPY_SEND, 0, 0, MACH_MSGH_BITS_COMPLEX);
    expect(&m, SILENCE, "a request without a reply port");
    make_request(&m, VSPK_ROLE_ROUTER, port);
    m.header.msgh_bits = MACH_MSGH_BITS_SET(MACH_MSG_TYPE_COPY_SEND, MACH_MSG_TYPE_MAKE_SEND, 0,
                                            MACH_MSGH_BITS_COMPLEX);
    expect(&m, SILENCE, "a request with a send right as reply port");

    make_request(&m, VSPK_ROLE_ROUTER, port);
    m.header.msgh_id = 0x12345678;
    expect(&m, DESTROYED, "an unknown message");
    make_request(&m, VSPK_ROLE_ROUTER, port);
    m.header.msgh_id = VSPK_MSG_ATTACH_REPLY;
    expect(&m, DESTROYED, "a reply sent to the broker");
    make_request(&m, VSPK_ROLE_ROUTER, port);
    m.header.msgh_id = VSPK_MSG_NOTIFY;
    expect(&m, DESTROYED, "a notification with a port in it");
    drop_port(port);
}

static void unusable_ports(void) {
    const mach_port_t self = mach_task_self();
    any_message m;

    make_request(&m, VSPK_ROLE_ROUTER, MACH_PORT_NULL);
    m.attach.client_port.disposition = MACH_MSG_TYPE_COPY_SEND;
    expect(&m, KERN_INVALID_RIGHT, "no client port");
    make_request(&m, VSPK_ROLE_ROUTER, new_port());
    m.attach.client_port.disposition = MACH_MSG_TYPE_MOVE_RECEIVE;
    expect(&m, KERN_INVALID_RIGHT, "a receive right as client port");
    mach_port_t port = new_port();
    make_request(&m, VSPK_ROLE_ROUTER, port);
    m.attach.client_port.disposition = MACH_MSG_TYPE_MAKE_SEND_ONCE;
    expect(&m, KERN_INVALID_RIGHT, "a send-once right as client port");

    mach_port_insert_right(self, port, port, MACH_MSG_TYPE_MAKE_SEND);
    drop_port(port);  // the send right becomes a dead name
    make_request(&m, VSPK_ROLE_ROUTER, port);
    m.attach.client_port.disposition = MACH_MSG_TYPE_COPY_SEND;
    expect(&m, KERN_INVALID_RIGHT, "a dead client port");
    mach_port_deallocate(self, port);

    make_request(&m, VSPK_ROLE_ROUTER, service);
    m.attach.client_port.disposition = MACH_MSG_TYPE_COPY_SEND;
    expect(&m, KERN_INVALID_RIGHT, "the service port as client port");

    vspk_attach_reply reply;
    memset(&reply, 0, sizeof reply);
    port = new_port();
    if (vspk_client_request(service, VSPK_ROLE_MONITOR, VSPK_PROTOCOL_VERSION, port, TIMEOUT_MS,
                            &reply) != KERN_SUCCESS || reply.status != 0) {
        report(false, "a monitor attaches");
        return;
    }
    make_request(&m, VSPK_ROLE_ROUTER, reply.liveness.name);
    m.attach.client_port.disposition = MACH_MSG_TYPE_COPY_SEND;
    expect(&m, KERN_INVALID_RIGHT, "the liveness port as client port");
    make_request(&m, VSPK_ROLE_ROUTER, reply.memory.name);
    m.attach.client_port.disposition = MACH_MSG_TYPE_COPY_SEND;
    expect(&m, KERN_INVALID_RIGHT, "the memory entry as client port");
    make_request(&m, VSPK_ROLE_ROUTER, port);
    expect(&m, KERN_INVALID_RIGHT, "the port of another attach as client port");

    // Nothing may pile up on the port that nobody reads.
    memset(&m, 0, sizeof m);
    m.header.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);
    m.header.msgh_size = sizeof m.notify;
    m.header.msgh_remote_port = reply.liveness.name;
    const kern_return_t kr = mach_msg(&m.header, MACH_SEND_MSG | MACH_SEND_TIMEOUT,
                                      m.header.msgh_size, 0, MACH_PORT_NULL, 0, MACH_PORT_NULL);
    if (kr != KERN_SUCCESS) mach_msg_destroy(&m.header);
    report(kr == MACH_SEND_TIMED_OUT, "the liveness port takes no messages");
    mach_port_deallocate(self, reply.liveness.name);
    mach_port_deallocate(self, reply.memory.name);
    drop_port(port);
}

static void forgeries(void) {
    vspk_attachment router, second;
    any_message m;
    if (vspk_client_attach(service_name, VSPK_ROLE_ROUTER, TIMEOUT_MS, &router) != 0) {
        report(false, "a router attaches");
        return;
    }
    const uint64_t record = vspk_load_u64(&router.shared->broker.router);
    // Port names are small multiples of 0x100 plus a few low bits; the broker's name for the
    // router's port is most likely among these.
    for (mach_port_t index = 1; index < 64; index++)
        for (mach_port_t low = 3; low < 256; low += 4) {
            memset(&m, 0, sizeof m);
            m.header.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);
            m.header.msgh_size = sizeof m.dead_name;
            m.header.msgh_remote_port = service;
            m.header.msgh_id = MACH_NOTIFY_DEAD_NAME;
            m.dead_name.not_port = index << 8 | low;
            mach_msg(&m.header, MACH_SEND_MSG | MACH_SEND_TIMEOUT, m.header.msgh_size, 0,
                     MACH_PORT_NULL, TIMEOUT_MS, MACH_PORT_NULL);
        }
    const int32_t status = vspk_client_attach(service_name, VSPK_ROLE_ROUTER, TIMEOUT_MS, &second);
    if (status == 0) vspk_client_detach(&second);
    report(status == VSPK_REFUSED_BUSY &&
               vspk_load_u64(&router.shared->broker.router) == record,
           "forged death notices do not remove the router");
    vspk_client_detach(&router);
    report(alive(), "the router's place is free after it left");
}

static void abandoned_requests(void) {
    any_message m;
    // The client gives up before it is answered, but keeps its port. The broker must not count it
    // as attached.
    const mach_port_t port = new_port(), reply_port = new_port();
    make_request(&m, VSPK_ROLE_ROUTER, port);
    m.header.msgh_remote_port = service;
    m.header.msgh_local_port = reply_port;
    const kern_return_t kr = mach_msg(&m.header, MACH_SEND_MSG | MACH_SEND_TIMEOUT,
                                      m.header.msgh_size, 0, MACH_PORT_NULL, TIMEOUT_MS,
                                      MACH_PORT_NULL);
    drop_port(reply_port);
    report(kr == KERN_SUCCESS && alive(), "a router that no longer waits for the answer");
    drop_port(port);
}

static uint32_t monitor_count(const vspk_attachment *a) {
    return vspk_load_u32(&a->shared->broker.monitor_count);
}

static void many_monitors(void) {
    enum { MANY = 200 };
    static vspk_attachment monitors[MANY];
    vspk_attachment first;
    if (vspk_client_attach(service_name, VSPK_ROLE_MONITOR, TIMEOUT_MS, &first) != 0) {
        report(false, "a monitor attaches");
        return;
    }
    const uint32_t before = monitor_count(&first);
    int granted = 0;
    int32_t status = 0;
    while (granted < MANY && status == 0) {
        status = vspk_client_attach(service_name, VSPK_ROLE_MONITOR, TIMEOUT_MS, &monitors[granted]);
        granted += status == 0;
    }
    printf("     %u monitors before, %d more\n", before, granted);
    report(status == KERN_RESOURCE_SHORTAGE && granted >= 8 &&
               monitor_count(&first) == before + (uint32_t)granted && alive(),
           "monitors beyond the limit are refused");
    for (int i = 0; i < granted; i++) vspk_client_detach(&monitors[i]);
    for (int i = 0; i < 100 && monitor_count(&first) != before; i++) usleep(20000);
    report(monitor_count(&first) == before, "their places are free again");
    vspk_client_detach(&first);
}

static bool notified(const vspk_attachment *a) {
    return vspk_client_wait(a, 2000) == VSPK_EVENT_NOTIFY;
}
static void drain(const vspk_attachment *a) {
    while (vspk_client_wait(a, 100) == VSPK_EVENT_NOTIFY) continue;
}

// Needs a broker that takes this user for coreaudiod's.
// Drivers that have been replaced and still run: if one heard that the broker was gone, it would
// attach again and replace the current one.
static void many_drivers(void) {
    enum { LIMIT = 16 };  // SPEC 3.2
    vspk_attachment drivers[LIMIT + 2];
    int granted = 0, told = 0;
    int32_t status = 0;
    while (granted < LIMIT + 2 &&
           (status = vspk_client_attach(service_name, VSPK_ROLE_DRIVER, TIMEOUT_MS,
                                        &drivers[granted])) == 0)
        granted++;
    if (granted == 0) return;  // this user may not have the role
    for (int i = 0; i < granted; i++) {
        vspk_client_event event;
        while ((event = vspk_client_wait(&drivers[i], 20)) == VSPK_EVENT_NOTIFY) {}
        told += event == VSPK_EVENT_BROKER_GONE;
    }
    report(told == 0, "no driver of many is told that the broker is gone");
    report(granted == LIMIT + 1 && status == KERN_RESOURCE_SHORTAGE,
           "a driver beyond the limit is refused");
    const uint64_t record = vspk_load_u64(&drivers[0].shared->broker.driver);
    vspk_client_detach(&drivers[0]);
    usleep(200000);
    status = vspk_client_attach(service_name, VSPK_ROLE_DRIVER, TIMEOUT_MS, &drivers[0]);
    report(status == 0 && vspk_load_u64(&drivers[0].shared->broker.driver) != record,
           "once an old driver is gone, a new one is granted");
    for (int i = status == 0 ? 0 : 1; i < granted; i++) vspk_client_detach(&drivers[i]);
    usleep(200000);
}

static void driver_role(void) {
    vspk_attachment first, driver, router;
    const int32_t status = vspk_client_attach(service_name, VSPK_ROLE_DRIVER, TIMEOUT_MS, &first);
    if (status == VSPK_REFUSED_NOT_COREAUDIOD) {
        puts("skip the driver role: this user may not have it");
        return;
    }
    report(status == 0, "a driver attaches");
    if (status != 0) return;
    const uint64_t record = vspk_load_u64(&first.shared->broker.driver);
    report(vspk_client_pid(record) == getpid(), "its process ID is in the memory");

    const bool replaced =
        vspk_client_attach(service_name, VSPK_ROLE_DRIVER, TIMEOUT_MS, &driver) == 0;
    report(replaced && vspk_load_u64(&driver.shared->broker.driver) != record,
           "a second driver replaces the first");
    if (!replaced) return;
    report(vspk_client_wait(&first, 100) == VSPK_EVENT_NONE,
           "the replaced driver is not told, so that it does not attach again");
    vspk_client_detach(&first);

    const bool routes = vspk_client_attach(service_name, VSPK_ROLE_ROUTER, TIMEOUT_MS, &router) == 0;
    report(routes && notified(&driver), "the driver is told that a router attached");
    if (!routes) return;
    report(vspk_load_u64(&driver.shared->broker.driver) != 0,
           "the first driver's end does not remove the second");
    drain(&driver);
    drain(&router);

    // Both roles are in this process, and the broker takes it for the router.
    report(vspk_client_notify(&router) == KERN_SUCCESS && notified(&driver),
           "the router's notification reaches the driver");

    // The driver reads nothing meanwhile. The broker must not wait for it.
    drain(&driver);
    int sent = 0;
    for (int i = 0; i < 1000; i++) {
        kern_return_t kr;
        while ((kr = vspk_client_notify(&router)) == MACH_SEND_TIMED_OUT) usleep(100);
        sent += kr == KERN_SUCCESS;
    }
    vspk_attachment monitor;
    const bool answers =
        vspk_client_attach(service_name, VSPK_ROLE_MONITOR, TIMEOUT_MS, &monitor) == 0;
    if (answers) vspk_client_detach(&monitor);
    int received = 0;
    while (vspk_client_wait(&driver, 200) == VSPK_EVENT_NOTIFY) received++;
    printf("     %d sent, %d received\n", sent, received);
    report(sent == 1000 && answers && received > 0 && received < sent,
           "a client that does not read holds up nobody");

    vspk_client_detach(&router);
    report(notified(&driver) && vspk_load_u64(&driver.shared->broker.router) == 0,
           "the driver is told that the router left");
    vspk_client_detach(&driver);
}

int vspk_abuse_broker(const char *name) {
    service_name = name;
    if (bootstrap_look_up(bootstrap_port, name, &service) != KERN_SUCCESS) {
        puts("FAIL no broker");
        return 1;
    }
    report(alive(), "a router attaches and leaves");
    malformed_requests();
    unusable_ports();
    forgeries();
    abandoned_requests();
    many_monitors();
    driver_role();
    many_drivers();
    mach_port_deallocate(mach_task_self(), service);
    return failures;
}
