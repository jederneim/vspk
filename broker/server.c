// SPDX-License-Identifier: BSL-1.0
//
// One thread handles one message at a time, from the service port or from the kernel. Only the code
// checks run beside it. Everything
// in a message except its trailer comes from a client that may be hostile. The memory itself can
// be written by the driver and the router, so the broker keeps its own state in private memory
// and only ever reads the router's configuration, through the checks in the protocol header.

#include "server.h"

#include <bsm/libbsm.h>
#include <errno.h>
#include <libproc.h>
#include <mach/mach_time.h>
#include <mach/mach_vm.h>
#include <os/log.h>
#include <pthread.h>
#include <pwd.h>
#include <stdio.h>
#include <string.h>
#include <sysexits.h>

#include "checker.h"
#include "policy.h"
#include "state.h"
#include "vspk/messages.h"
#include "vspk/protocol.h"

typedef struct {
    mach_port_t port;      // send right, watched for its death; null = nobody attached
    mach_port_t liveness;  // receive right; the client watches for its death
    pid_t pid;
    int pid_version;   // tells an exec or a reused process ID
} client;

// Code checks at the same time. More requests are refused with KERN_RESOURCE_SHORTAGE.
#define MAX_CHECKS 16
// Message on `notices` from a check's thread: this plus the index of the check
#define CHECK_DONE 0x1000

typedef struct server server;

// An attach request that waits for the check of the client's code
typedef struct {
    server *server;  // null = free
    vspk_attach_request request;
    audit_token_t token;
    vspk_code_check code;
    char why[160];
    uint32_t done;  // set last by the thread, read first by the server
} check;

struct server {
    vspk_server_options options;
    os_log_t log;
    mach_port_t notices;  // receives the kernel's notifications about clients, and CHECK_DONE
    mach_port_t set;      // service and notices
    vspk_shared *shared;
    mach_vm_size_t size;
    mach_port_t memory;            // entry, read-write
    mach_port_t memory_read_only;  // entry
    bool audio_uid_known;
    uid_t audio_uid;
    client driver, router;
    client replaced[VSPK_MAX_REPLACED];  // drivers that others have replaced and that still run
    client monitors[VSPK_MAX_MONITORS];
    uint32_t generation;  // number of the last attach
    vspk_record_writer saved_writer;
    vspk_config saved;  // as in state.plist and in the broker's block
    check checks[MAX_CHECKS];
};

typedef union {
    mach_msg_header_t header;
    vspk_attach_request attach;
    vspk_notify notify;
    mach_dead_name_notification_t dead_name;
    char bytes[1024];  // any larger message is destroyed by the kernel
} message;

// ------------------------------------------------------------------------------------------------
// Clients

static bool attached(const client *c) { return c->port != MACH_PORT_NULL; }

static bool sent_by(const client *c, const audit_token_t *token) {
    return attached(c) && c->pid == audit_token_to_pid(*token) &&
           c->pid_version == audit_token_to_pidversion(*token);
}

static client *free_place(client *places, size_t count) {
    for (size_t i = 0; i < count; i++)
        if (!attached(&places[i])) return &places[i];
    return NULL;
}

// Null if the port stands for no client.
static client *client_of(server *s, mach_port_t port) {
    if (port == s->driver.port) return &s->driver;
    if (port == s->router.port) return &s->router;
    for (size_t i = 0; i < VSPK_MAX_REPLACED; i++)
        if (port == s->replaced[i].port) return &s->replaced[i];
    for (size_t i = 0; i < VSPK_MAX_MONITORS; i++)
        if (port == s->monitors[i].port) return &s->monitors[i];
    return NULL;
}

static bool is_replaced(const server *s, const client *c) {
    return c >= s->replaced && c < s->replaced + VSPK_MAX_REPLACED;
}

static void publish_monitor_count(server *s) {
    uint32_t count = 0;
    for (size_t i = 0; i < VSPK_MAX_MONITORS; i++) count += attached(&s->monitors[i]);
    vspk_store_u32(&s->shared->broker.monitor_count, count);
}

static void send_notify(server *s, const client *to) {
    if (!attached(to)) return;
    vspk_notify notify;
    memset(&notify, 0, sizeof notify);
    notify.header.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);
    notify.header.msgh_size = sizeof notify;
    notify.header.msgh_remote_port = to->port;
    notify.header.msgh_id = VSPK_MSG_NOTIFY;
    // Never wait. If the queue is full, the client has notifications it has not read yet. It will
    // look at the memory after reading them, and so also see this change.
    const kern_return_t kr = mach_msg(&notify.header, MACH_SEND_MSG | MACH_SEND_TIMEOUT,
                                      sizeof notify, 0, MACH_PORT_NULL, 0, MACH_PORT_NULL);
    if (kr != KERN_SUCCESS) {
        // A message that timed out comes back with its own reference to the port.
        mach_msg_destroy(&notify.header);
        os_log_debug(s->log, "notification to pid %d not sent: 0x%x", (int)to->pid, kr);
    }
}

// Saves the router's configuration if it is usable and differs from the saved one.
static void save_config(server *s) {
    vspk_config published, wanted;
    if (!vspk_config_load(s->shared, &published) || !vspk_state_from_config(&published, &wanted) ||
        memcmp(&wanted, &s->saved, sizeof wanted) == 0)
        return;
    if (!vspk_state_save(s->options.directory, &wanted)) {
        // s->saved keeps the old value, so the next notification tries again.
        os_log_error(s->log, "cannot save the configuration: %{darwin.errno}d", errno);
        return;
    }
    s->saved = wanted;
    vspk_saved_config_store(s->shared, &s->saved_writer, &s->saved);
    os_log(s->log, "saved configuration: configured %u, output rate %u, %u rates",
           s->saved.configured, s->saved.output_rate, s->saved.rate_count);
}

static void release_client(client *c) {
    // If the port is dead already, its notification is on the way and finds no client any more.
    mach_port_t previous = MACH_PORT_NULL;
    if (mach_port_request_notification(mach_task_self(), c->port, MACH_NOTIFY_DEAD_NAME, 0,
                                       MACH_PORT_NULL, MACH_MSG_TYPE_MAKE_SEND_ONCE,
                                       &previous) == KERN_SUCCESS &&
        MACH_PORT_VALID(previous))
        mach_port_deallocate(mach_task_self(), previous);
    mach_port_deallocate(mach_task_self(), c->port);
    mach_port_mod_refs(mach_task_self(), c->liveness, MACH_PORT_RIGHT_RECEIVE, -1);
    memset(c, 0, sizeof *c);
}

static void detach(server *s, client *c) {
    if (!attached(c)) return;
    const char *role = c == &s->driver     ? "driver"
                       : c == &s->router   ? "router"
                       : is_replaced(s, c) ? "replaced driver"
                                           : "monitor";
    os_log(s->log, "%{public}s pid %d is gone", role, (int)c->pid);
    release_client(c);
    if (c == &s->driver) {
        vspk_store_u64(&s->shared->broker.driver, 0);
        send_notify(s, &s->router);
    } else if (c == &s->router) {
        // Its last notification may still wait in the other queue and will then be ignored, so
        // its work is done here.
        save_config(s);
        vspk_store_u64(&s->shared->broker.router, 0);
        send_notify(s, &s->driver);
    } else if (!is_replaced(s, c)) {
        publish_monitor_count(s);
    }
}

static bool port_is_dead(mach_port_t port) {
    mach_port_type_t type = 0;
    return mach_port_type(mach_task_self(), port, &type) != KERN_SUCCESS ||
           !(type & MACH_PORT_TYPE_SEND);
}

// Whether a port that a client sent can stand for this client: not one of the broker's own
// ports, which never die, and not one that already stands for another attach.
static bool port_is_usable(server *s, mach_port_t port) {
    mach_port_type_t type = 0;
    if (!MACH_PORT_VALID(port) || port == s->memory || port == s->memory_read_only ||
        port == mach_task_self() || port == bootstrap_port)
        return false;
    if (mach_port_type(mach_task_self(), port, &type) != KERN_SUCCESS ||
        (type & MACH_PORT_TYPE_RECEIVE))
        return false;
    return client_of(s, port) == NULL;
}

// Makes the sender a client. On success its port right belongs to *out.
static kern_return_t add_client(server *s, uint32_t role, mach_port_t port,
                                const audit_token_t *token, client **out) {
    client *slot = role == VSPK_ROLE_DRIVER ? &s->driver : &s->router;
    if (role == VSPK_ROLE_MONITOR) slot = free_place(s->monitors, VSPK_MAX_MONITORS);
    if (!slot) return KERN_RESOURCE_SHORTAGE;
    // Where the present driver goes. Only a driver finds its slot taken.
    client *replaced = NULL;
    if (attached(slot)) {
        replaced = free_place(s->replaced, VSPK_MAX_REPLACED);
        if (!replaced) return KERN_RESOURCE_SHORTAGE;
    }
    // A port for each attach, because a process can watch one port only once: with a common port,
    // the second attach of a process would silence the first. Nobody reads it, so nothing may be
    // queued on it.
    mach_port_t liveness = MACH_PORT_NULL, previous = MACH_PORT_NULL;
    mach_port_options_t port_options = {.flags = MPO_QLIMIT,
                                        .mpl = {.mpl_qlimit = MACH_PORT_QLIMIT_ZERO}};
    kern_return_t kr = mach_port_construct(mach_task_self(), &port_options, 0, &liveness);
    if (kr != KERN_SUCCESS) return kr;
    // Also reports a port that is dead already.
    kr = mach_port_request_notification(mach_task_self(), port, MACH_NOTIFY_DEAD_NAME, 1,
                                        s->notices, MACH_MSG_TYPE_MAKE_SEND_ONCE, &previous);
    if (kr != KERN_SUCCESS) {
        mach_port_mod_refs(mach_task_self(), liveness, MACH_PORT_RIGHT_RECEIVE, -1);
        return kr;
    }
    if (MACH_PORT_VALID(previous)) mach_port_deallocate(mach_task_self(), previous);

    if (replaced) {
        os_log(s->log, "driver pid %d is replaced", (int)slot->pid);
        // Its liveness port stays until it is gone. If the port died now, a driver that still runs
        // would attach again, and the two would replace each other for ever.
        *replaced = *slot;
    }
    *slot = (client){.port = port,
                     .liveness = liveness,
                     .pid = audit_token_to_pid(*token),
                     .pid_version = audit_token_to_pidversion(*token)};
    const uint64_t record = vspk_client_pack(slot->pid, ++s->generation);
    if (role == VSPK_ROLE_DRIVER) vspk_store_u64(&s->shared->broker.driver, record);
    else if (role == VSPK_ROLE_ROUTER) vspk_store_u64(&s->shared->broker.router, record);
    else publish_monitor_count(s);
    *out = slot;
    return KERN_SUCCESS;
}

// ------------------------------------------------------------------------------------------------
// Messages

static bool audio_uid_known(server *s) {
    if (!s->audio_uid_known) {
        const struct passwd *entry = getpwnam(s->options.audio_user);
        if (entry) {
            s->audio_uid = entry->pw_uid;
            s->audio_uid_known = true;
        } else {
            os_log_error(s->log, "no user %{public}s", s->options.audio_user);
        }
    }
    return s->audio_uid_known;
}

static void client_path(audit_token_t token, char *path, uint32_t size) {
    const int length = proc_pidpath_audittoken(&token, path, size);
    if (length <= 0) snprintf(path, size, "?");
    // The client chooses this text; keep it on one line of the log.
    for (char *c = path; *c; c++)
        if ((unsigned char)*c < 0x20 || *c == 0x7f) *c = '?';
}

// Whatever kind of right the client sent.
static void release_client_port(const vspk_attach_request *request) {
    const mach_port_t port = request->client_port.name;
    if (!MACH_PORT_VALID(port)) return;
    if (request->client_port.disposition == MACH_MSG_TYPE_PORT_RECEIVE)
        mach_port_mod_refs(mach_task_self(), port, MACH_PORT_RIGHT_RECEIVE, -1);
    else
        mach_port_deallocate(mach_task_self(), port);
}

// Takes over the send-once right `to`.
static kern_return_t send_reply(server *s, mach_port_t to, int32_t status, vspk_access access,
                                mach_port_t liveness) {
    vspk_attach_reply reply;
    memset(&reply, 0, sizeof reply);
    reply.header.msgh_bits =
        MACH_MSGH_BITS_SET(MACH_MSG_TYPE_MOVE_SEND_ONCE, 0, 0, MACH_MSGH_BITS_COMPLEX);
    reply.header.msgh_size = sizeof reply;
    reply.header.msgh_remote_port = to;
    reply.header.msgh_id = VSPK_MSG_ATTACH_REPLY;
    reply.body.msgh_descriptor_count = 2;
    reply.memory.type = MACH_MSG_PORT_DESCRIPTOR;
    reply.memory.disposition = MACH_MSG_TYPE_COPY_SEND;
    reply.liveness.type = MACH_MSG_PORT_DESCRIPTOR;
    reply.liveness.disposition = status == 0 ? MACH_MSG_TYPE_MAKE_SEND : MACH_MSG_TYPE_COPY_SEND;
    if (status == 0) {
        reply.memory.name = access == VSPK_ACCESS_READ_WRITE ? s->memory : s->memory_read_only;
        reply.liveness.name = liveness;
        reply.size_low = (uint32_t)s->size;
        reply.size_high = (uint32_t)(s->size >> 32);
    }
    reply.status = status;
    reply.protocol_version = VSPK_PROTOCOL_VERSION;
    const kern_return_t kr = mach_msg(&reply.header, MACH_SEND_MSG | MACH_SEND_TIMEOUT,
                                      sizeof reply, 0, MACH_PORT_NULL, 0, MACH_PORT_NULL);
    // If the message was not sent, its rights are still ours.
    if (kr != KERN_SUCCESS) mach_msg_destroy(&reply.header);
    return kr;
}

// Decides and answers. Takes over the request's two port rights.
static void finish_attach(server *s, const vspk_attach_request *request, const audit_token_t *token,
                          vspk_code_check code, const char *why) {
    char path[PROC_PIDPATHINFO_MAXSIZE];
    const pid_t pid = audit_token_to_pid(*token);
    client_path(*token, path, sizeof path);

    // The death of a router may be known to the kernel before its notification is read.
    if (request->role == VSPK_ROLE_ROUTER && attached(&s->router) && port_is_dead(s->router.port))
        detach(s, &s->router);

    vspk_attach_facts facts = {.protocol_version = request->protocol_version,
                               .role = request->role,
                               .euid = audit_token_to_euid(*token),
                               .code = code,
                               .router_attached = attached(&s->router)};
    if (facts.role == VSPK_ROLE_DRIVER) {
        facts.audio_uid_known = audio_uid_known(s);
        facts.audio_uid = s->audio_uid;
    }
    const vspk_decision decision = vspk_policy_decide(&facts);

    int32_t status = decision.status;
    client *added = NULL;
    if (status == 0 && (request->client_port.disposition != MACH_MSG_TYPE_PORT_SEND ||
                        !port_is_usable(s, request->client_port.name)))
        status = KERN_INVALID_RIGHT;
    if (status == 0) status = add_client(s, facts.role, request->client_port.name, token, &added);
    if (!added) release_client_port(request);

    const char *role = facts.role == VSPK_ROLE_DRIVER    ? "driver"
                       : facts.role == VSPK_ROLE_ROUTER  ? "router"
                       : facts.role == VSPK_ROLE_MONITOR ? "monitor"
                                                         : "unknown role";
    if (status == 0)
        os_log(s->log, "granted: %{public}s, pid %d, uid %u, %{public}s", role, (int)pid,
               facts.euid, path);
    else
        os_log_error(s->log, "refused: %{public}s, pid %d, uid %u, %{public}s: %{public}s (0x%x) %{public}s",
                     role, (int)pid, facts.euid, path, vspk_status_string(status), status, why);

    const kern_return_t kr = send_reply(s, request->header.msgh_remote_port, status,
                                        decision.access, added ? added->liveness : MACH_PORT_NULL);
    if (kr != KERN_SUCCESS) {
        os_log_error(s->log, "no reply to pid %d: 0x%x", (int)pid, kr);
        if (added) detach(s, added);
    } else if (added == &s->driver) {
        send_notify(s, &s->router);
    } else if (added == &s->router) {
        send_notify(s, &s->driver);
    }
}

// ---- Code checks. They take a while, up to VSPK_CHECK_SECONDS if the client is hostile, so each
// runs on a thread of its own. The thread touches nothing but its `check`.

static void *run_check(void *argument) {
    check *c = argument;
    c->code = vspk_checker_run(c->server->options.directory, c->server->options.owner, &c->token,
                               c->why, sizeof c->why);
    // The server's thread owns the check from here on, so nothing below may use it.
    const mach_port_t notices = c->server->notices;
    const mach_msg_id_t id = CHECK_DONE + (mach_msg_id_t)(c - c->server->checks);
    __atomic_store_n(&c->done, 1, __ATOMIC_RELEASE);
    mach_msg_header_t done;
    memset(&done, 0, sizeof done);
    done.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_MAKE_SEND, 0);
    done.msgh_size = sizeof done;
    done.msgh_remote_port = notices;
    done.msgh_id = id;
    // Waits if the queue is full; the server's thread always reads on.
    mach_msg(&done, MACH_SEND_MSG, sizeof done, 0, MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE,
             MACH_PORT_NULL);
    return NULL;
}

// Takes over the request's port rights, unless it returns false.
static bool start_check(server *s, const vspk_attach_request *request, const audit_token_t *token) {
    check *c = NULL;
    for (size_t i = 0; i < MAX_CHECKS && !c; i++)
        if (!s->checks[i].server) c = &s->checks[i];
    if (!c) return false;
    *c = (check){.server = s, .request = *request, .token = *token};
    pthread_attr_t attributes;
    pthread_t thread;
    bool started = false;
    if (pthread_attr_init(&attributes) == 0) {
        started = pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED) == 0 &&
                  pthread_create(&thread, &attributes, run_check, c) == 0;
        pthread_attr_destroy(&attributes);
    }
    if (!started) c->server = NULL;
    return started;
}

static void finish_check(server *s, size_t index) {
    check *c = &s->checks[index];
    // Always true: the message is sent after it. This orders the two threads' memory accesses.
    if (!__atomic_load_n(&c->done, __ATOMIC_ACQUIRE)) return;
    finish_attach(s, &c->request, &c->token, c->code, c->why);
    memset(c, 0, sizeof *c);
}

// Rights that somebody has taken over are removed from the message; the caller destroys the rest.
static void handle_attach(server *s, vspk_attach_request *request, const audit_token_t *token) {
    // A reply to a send-once right cannot block and cannot be sent anywhere twice. Without one
    // the client gets no answer; if it sent one, it learns that the right was destroyed.
    if (request->header.msgh_size != sizeof *request ||
        !(request->header.msgh_bits & MACH_MSGH_BITS_COMPLEX) ||
        request->body.msgh_descriptor_count != 1 ||
        request->client_port.type != MACH_MSG_PORT_DESCRIPTOR ||
        MACH_MSGH_BITS_REMOTE(request->header.msgh_bits) != MACH_MSG_TYPE_PORT_SEND_ONCE ||
        !MACH_PORT_VALID(request->header.msgh_remote_port)) {
        os_log_error(s->log, "malformed attach request from pid %d",
                     (int)audit_token_to_pid(*token));
        return;
    }
    if (!vspk_policy_needs_code(request->protocol_version, request->role)) {
        finish_attach(s, request, token, VSPK_CODE_NOT_CHECKED, "");
    } else if (!start_check(s, request, token)) {
        os_log_error(s->log, "refused: pid %d, too many code checks at once",
                     (int)audit_token_to_pid(*token));
        release_client_port(request);
        send_reply(s, request->header.msgh_remote_port, KERN_RESOURCE_SHORTAGE, VSPK_ACCESS_NONE,
                   MACH_PORT_NULL);
    }
    request->client_port.name = MACH_PORT_NULL;
    request->header.msgh_remote_port = MACH_PORT_NULL;
}

static void handle_notify(server *s, const vspk_notify *notify, const audit_token_t *token) {
    if (notify->header.msgh_size != sizeof *notify ||
        (notify->header.msgh_bits & MACH_MSGH_BITS_COMPLEX))
        return;
    if (sent_by(&s->router, token)) {
        save_config(s);
        send_notify(s, &s->driver);
    } else if (sent_by(&s->driver, token)) {
        send_notify(s, &s->router);
    }
}

// Messages on `notices` come from the kernel and from this process only: nobody else ever gets a
// right to that port.
static void handle_notice(server *s, message *m) {
    if (m->header.msgh_id >= CHECK_DONE && m->header.msgh_id < CHECK_DONE + MAX_CHECKS) {
        finish_check(s, (size_t)(m->header.msgh_id - CHECK_DONE));
        mach_msg_destroy(&m->header);
        return;
    }
    if (m->header.msgh_id != MACH_NOTIFY_DEAD_NAME) {
        mach_msg_destroy(&m->header);  // a cancelled notification
        return;
    }
    const mach_port_t port = m->dead_name.not_port;
    client *dead = MACH_PORT_VALID(port) ? client_of(s, port) : NULL;
    if (dead) detach(s, dead);
    // The notification comes with a reference of its own, so the name was not reused until here.
    mach_port_deallocate(mach_task_self(), port);
}

static void handle_message(server *s, message *m) {
    if (m->header.msgh_local_port == s->notices) {
        handle_notice(s, m);
        return;
    }
    const mach_msg_audit_trailer_t *trailer =
        (const void *)(m->bytes + round_msg(m->header.msgh_size));
    if (trailer->msgh_trailer_type == MACH_MSG_TRAILER_FORMAT_0 &&
        trailer->msgh_trailer_size >= sizeof *trailer) {
        const audit_token_t token = trailer->msgh_audit;
        if (m->header.msgh_id == VSPK_MSG_ATTACH) handle_attach(s, &m->attach, &token);
        else if (m->header.msgh_id == VSPK_MSG_NOTIFY) handle_notify(s, &m->notify, &token);
    }
    mach_msg_destroy(&m->header);
}

// ------------------------------------------------------------------------------------------------
// Start

static kern_return_t create_memory(server *s) {
    s->size = mach_vm_round_page(sizeof(vspk_shared));
    mach_vm_address_t address = 0;
    kern_return_t kr =
        mach_vm_allocate(mach_task_self(), &address, s->size, VM_FLAGS_ANYWHERE);  // zeroed
    if (kr != KERN_SUCCESS) return kr;
    s->shared = (vspk_shared *)address;

    memory_object_size_t size = s->size, size_read_only = s->size;
    kr = mach_make_memory_entry_64(mach_task_self(), &size, address, VM_PROT_READ | VM_PROT_WRITE,
                                   &s->memory, MACH_PORT_NULL);
    if (kr != KERN_SUCCESS) return kr;
    kr = mach_make_memory_entry_64(mach_task_self(), &size_read_only, address, VM_PROT_READ,
                                   &s->memory_read_only, MACH_PORT_NULL);
    if (kr != KERN_SUCCESS) return kr;
    return size == s->size && size_read_only == s->size ? KERN_SUCCESS : KERN_NO_SPACE;
}

static kern_return_t create_ports(server *s) {
    const mach_port_t self = mach_task_self();
    kern_return_t kr = mach_port_allocate(self, MACH_PORT_RIGHT_RECEIVE, &s->notices);
    if (kr == KERN_SUCCESS) kr = mach_port_allocate(self, MACH_PORT_RIGHT_PORT_SET, &s->set);
    if (kr == KERN_SUCCESS) kr = mach_port_insert_member(self, s->notices, s->set);
    if (kr == KERN_SUCCESS) kr = mach_port_insert_member(self, s->options.service, s->set);
    return kr;
}

static void restore_config(server *s) {
    memset(&s->saved, 0, sizeof s->saved);  // not configured
    switch (vspk_state_load(s->options.directory, &s->saved)) {
    case VSPK_STATE_LOADED:
        os_log(s->log, "restored configuration: configured %u, output rate %u, %u rates",
               s->saved.configured, s->saved.output_rate, s->saved.rate_count);
        break;
    case VSPK_STATE_MISSING: os_log(s->log, "no saved configuration"); break;
    case VSPK_STATE_UNUSABLE:
        os_log_error(s->log, "the saved configuration is unusable; starting without one");
        break;
    }
    vspk_record_writer_init(&s->saved_writer, mach_absolute_time());
    vspk_saved_config_store(s->shared, &s->saved_writer, &s->saved);
}

int vspk_server_run(const vspk_server_options *options) {
    static server s;
    memset(&s, 0, sizeof s);
    s.options = *options;
    s.log = os_log_create("io.github.jederneim.vspk", "broker");

    kern_return_t kr = create_memory(&s);
    if (kr == KERN_SUCCESS) kr = create_ports(&s);
    if (kr != KERN_SUCCESS) {
        os_log_error(s.log, "cannot create the memory and ports: 0x%x", kr);
        return EX_OSERR;
    }
    restore_config(&s);
    vspk_shared_init(s.shared);  // makes it valid, so last
    os_log(s.log, "serving %llu bytes", (unsigned long long)s.size);

    for (;;) {
        message m;
        // The kernel writes only what it received.
        memset(&m, 0, sizeof m);
        kr = mach_msg(&m.header,
                      MACH_RCV_MSG | MACH_RCV_TRAILER_TYPE(MACH_MSG_TRAILER_FORMAT_0) |
                          MACH_RCV_TRAILER_ELEMENTS(MACH_RCV_TRAILER_AUDIT),
                      0, sizeof m, s.set, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
        if (kr == KERN_SUCCESS) {
            handle_message(&s, &m);
        } else if (kr != MACH_RCV_TOO_LARGE && kr != MACH_RCV_INTERRUPTED) {
            os_log_error(s.log, "cannot receive: 0x%x", kr);
            return EX_OSERR;
        }
    }
}
