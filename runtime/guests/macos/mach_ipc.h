/**
 * @file mach_ipc.h
 * @brief The task's Mach port name space as xnu keeps it (osfmk/ipc): entries named index << 8 | generation, each
 * holding send (with user references), receive, send-once, port-set or dead-name rights; ports with make-send and
 * send-right counts, a queue limit, a context or guard, and port-set membership. Kernel objects (the task, thread
 * and host ports, clocks, semaphores) are ports whose receiver is the kernel. Every call takes the space's lock
 * itself and returns a kern_return_t as xnu's mach_port_* calls do; a guard violation the Mac makes fatal ends the
 * process with SIGKILL as the Mac does (runtime/tools/macos/ports.c recorded on Mac14,3, macOS 26.4.1).
 */
#ifndef RL_MACOS_MACH_IPC_H
#define RL_MACOS_MACH_IPC_H

#include "mac_priv.h"

#include <stdbool.h>
#include <stdint.h>

/** @brief Rights as mach_port_right_t numbers them, and the type bits of mach_port_type(). */
enum {
    MAC_RIGHT_SEND = 0,
    MAC_RIGHT_RECEIVE = 1,
    MAC_RIGHT_SEND_ONCE = 2,
    MAC_RIGHT_PORT_SET = 3,
    MAC_RIGHT_DEAD_NAME = 4,
    MAC_RIGHT_NUMBER = 6,
    MAC_TYPE_SEND = 0x10000,
    MAC_TYPE_RECEIVE = 0x20000,
    MAC_TYPE_SEND_ONCE = 0x40000,
    MAC_TYPE_PORT_SET = 0x80000,
    MAC_TYPE_DEAD_NAME = 0x100000,
    MAC_UREFS_MAX = 0xffff,
};

/** @brief Message dispositions (mach_msg_type_name_t). */
enum {
    MAC_MSGT_MOVE_RECEIVE = 16,
    MAC_MSGT_MOVE_SEND = 17,
    MAC_MSGT_MOVE_SEND_ONCE = 18,
    MAC_MSGT_COPY_SEND = 19,
    MAC_MSGT_MAKE_SEND = 20,
    MAC_MSGT_MAKE_SEND_ONCE = 21,
};

/** @brief The kern_return_t values the space answers. */
enum {
    MAC_KERN_SUCCESS = 0,
    MAC_KERN_INVALID_ADDRESS = 1,
    MAC_KERN_NO_SPACE = 3,
    MAC_KERN_INVALID_ARGUMENT = 4,
    MAC_KERN_FAILURE = 5,
    MAC_KERN_RESOURCE_SHORTAGE = 6,
    MAC_KERN_ALREADY_IN_SET = 11,
    MAC_KERN_NOT_IN_SET = 12,
    MAC_KERN_NAME_EXISTS = 13,
    MAC_KERN_INVALID_NAME = 15,
    MAC_KERN_INVALID_TASK = 16,
    MAC_KERN_INVALID_RIGHT = 17,
    MAC_KERN_INVALID_VALUE = 18,
    MAC_KERN_INVALID_CAPABILITY = 20,
    MAC_KERN_RIGHT_EXISTS = 21,
    MAC_KERN_DENIED = 53,
    MAC_SEND_INVALID_DEST = 0x10000003,
};

/** @brief What a kernel-owned port stands for (its kobject type). */
typedef enum mac_ko {
    MAC_KO_NONE,
    MAC_KO_TASK,
    MAC_KO_THREAD,
    MAC_KO_HOST,
    MAC_KO_CLOCK,
    MAC_KO_SEMAPHORE,
    MAC_KO_BOOTSTRAP,
    MAC_KO_OPAQUE,
    MAC_KO_MEMENTRY,
    MAC_KO_PSET,
    MAC_KO_IOMAIN,
    MAC_KO_TIMER,
    MAC_KO_VOUCHER,
    MAC_KO_EVENTLINK,
} mac_ko;

/** @brief The names the layer gives its kernel ports at start: the task and thread names the Mac gives a new
 * process (runtime/tools/macos/traps1.c), the host, clocks and bootstrap after them. */
#define MAC_NAME_TASK 0x203u
#define MAC_NAME_THREAD 0x103u
#define MAC_NAME_HOST 0x303u
#define MAC_NAME_SYSTEM_CLOCK 0x803u
#define MAC_NAME_CALENDAR_CLOCK 0x903u
#define MAC_NAME_BOOTSTRAP 0xa03u

/** @brief mach_port_status_t, as mach_port_get_attributes(MACH_PORT_RECEIVE_STATUS) fills it (10 words). */
typedef struct mac_port_status {
    uint32_t pset, seqno, mscount, qlimit, msgcount, sorights, srights, pdrequest, nsrequest, flags;
} mac_port_status;

/** @brief Empties the space and fills it as a new process finds it: send rights to its task, thread, host, clock
 * and bootstrap ports under their fixed names. */
void mac_ipc_reset(void);

/** @brief A new kernel port of kind ko standing for object id, with one send right in the space under a fresh
 * name; 0 when the space is full. */
uint32_t mac_ipc_kernel_send(mac_ko ko, uint64_t id);

/** @brief The kind and object of the port the send or send-once right name denotes: MAC_KO_NONE for a port a task
 * receives on, or when name is no live right. */
mac_ko mac_ipc_kobject(uint32_t name, uint64_t *id);

/** @brief Ends the kernel object the send right name denotes, as a routine that consumes the right and destroys the
 * object does (semaphore_destroy): one user reference of name is taken, and every other right to the port becomes a
 * dead name. */
void mac_ipc_kernel_destroy(uint32_t name);

int32_t mac_ipc_allocate(uint32_t right, uint32_t *name);
int32_t mac_ipc_allocate_name(uint32_t right, uint32_t name);
int32_t mac_ipc_deallocate(uint32_t name);
int32_t mac_ipc_destroy(uint32_t name);
int32_t mac_ipc_mod_refs(uint32_t name, uint32_t right, int32_t delta);
int32_t mac_ipc_get_refs(uint32_t name, uint32_t right, uint32_t *urefs);
int32_t mac_ipc_type(uint32_t name, uint32_t *type);
int32_t mac_ipc_insert_right(uint32_t name, uint32_t poly, uint32_t disposition);
int32_t mac_ipc_move_member(uint32_t member, uint32_t after);
int32_t mac_ipc_insert_member(uint32_t name, uint32_t pset);
int32_t mac_ipc_extract_member(uint32_t name, uint32_t pset);
int32_t mac_ipc_construct(const uint8_t options[24], uint64_t context, uint32_t *name);
int32_t mac_ipc_destruct(uint32_t name, int32_t srdelta, uint64_t guard);
int32_t mac_ipc_guard(uint32_t name, uint64_t guard, uint64_t flags);
int32_t mac_ipc_unguard(uint32_t name, uint64_t guard);
int32_t mac_ipc_get_attributes(uint32_t name, int32_t flavor, uint32_t *info, uint32_t *count);

/** @brief One row of mach_port_space_info's table (ipc_info_name_t): the object is an opaque nonzero tag for an entry
 * that holds a port or port set, next the free-list link of a free entry, collision and hash always 0. */
typedef struct mac_ipc_name_info {
    uint32_t name, collision, type, urefs, object, next, hash;
} mac_ipc_name_info;

/** @brief A message mach_port_peek found: its size as the kernel holds it, its id, and whether the kernel sent it. */
typedef struct mac_ipc_peeked {
    uint32_t size;
    int32_t id;
    bool kernel;
} mac_ipc_peeked;

/** @brief A port right in flight, taken out of the space as a message descriptor takes it: the port (0 for none,
 * 0xffffffff for a dead right) and the disposition it arrives with (16 receive, 17 send, 18 send-once). */
typedef struct mac_right {
    uint32_t port;
    uint32_t type;
} mac_right;

/** @brief The descriptor kinds of a complex message, as mach_msg_descriptor_type_t numbers them. */
enum {
    MAC_DESC_PORT = 0,
    MAC_DESC_OOL = 1,
    MAC_DESC_OOL_PORTS = 2,
    MAC_DESC_OOL_VOLATILE = 3,
    MAC_DESC_GUARDED = 4,
};

/**
 * @brief One descriptor of a message (mach_msg.c parses the user layout into it and writes it back): the port name and
 * disposition the sender gave (then the right taken, then the name it arrived under), out-of-line bytes the layer
 * copied, or out-of-line port names and the rights taken for them. bad marks memory the sender's address did not
 * cover: the send fails there with MACH_SEND_INVALID_MEMORY, after the rights before it were taken.
 */
typedef struct mac_kdesc {
    uint8_t type;
    uint8_t disp;
    uint8_t copy;
    uint8_t dealloc;
    uint16_t flags;
    bool bad;
    uint32_t name;
    uint32_t count;
    uint64_t address;
    uint64_t context;
    uint8_t *data;
    uint32_t *names;
    mac_right right;
    mac_right *rights;
} mac_kdesc;

/**
 * @brief A message between the task's own ports, whatever side of the trap it is on: the header fields as the user
 * layout has them (bits, size, remote, local, voucher, id), the reply right in flight once taken, the descriptors and
 * the inline bytes after them. The memory belongs to whoever holds the message; mac_msg_release frees it.
 */
typedef struct mac_msg {
    uint32_t bits;
    uint32_t size;
    uint32_t remote;
    uint32_t local;
    uint32_t voucher;
    int32_t id;
    mac_right reply;
    mac_right vright;
    uint32_t ndesc;
    mac_kdesc *desc;
    uint8_t *body;
    uint32_t blen;
} mac_msg;

/** @brief A new send right to the live kernel port of kind ko standing for object id, as the kernel makes one from
 * its own reference to an object it hands out again (a voucher, a task name port); port 0 when there is none. */
mac_right mac_ipc_kernel_find(mac_ko ko, uint64_t id);

/** @brief Ends the kernel port the send right name denotes, its rights becoming dead names, as a routine that takes
 * its target with consume_ref ends it (mach_eventlink_destroy): with take, one user reference of name goes first, as
 * a move-send destination is consumed. */
void mac_ipc_kernel_end(uint32_t name, bool take);

/** @brief The voucher and eventlink layers forget the object id whose port lost its last send right (the kernel's
 * no-senders handling), called with the space's lock held. */
void mac_voucher_gone(uint64_t id);
void mac_eventlink_gone(uint64_t id);

/** @brief Frees the memory of m (not the rights in it) and empties it. */
void mac_msg_release(mac_msg *m);

/** @brief What mac_ipc_msg_send is asked besides the message. */
enum {
    MAC_SEND_FLAG_TIMEOUT = 1,
    MAC_SEND_FLAG_NOTIFY = 2,
    MAC_SEND_FLAG_KOBJECT_CALL = 4,
};

/**
 * @brief The send half of mach_msg as ipc_kmsg_copyin and ipc_mqueue_send do it: takes the header's destination and
 * reply rights and every descriptor's rights out of the space, then queues m on the destination port, waiting while
 * its queue is full (timeout_ns < 0: for ever). 0 when queued (m is the queue's now and comes back empty), a
 * mach_msg error with nothing taken, or MACH_SEND_TIMED_OUT once the rights were taken: then they are put back as a
 * pseudo-receive puts them (m holds the names and the header bits of the copied-in rights) for the caller to write
 * back. A kobject call whose destination turns out to be a queue ends the process, as the Mac's guard does.
 */
uint32_t mac_ipc_msg_send(mac_msg *m, uint32_t flags, int64_t timeout_ns);

/** @brief A receive: the name, options, buffer address and size and trailer size asked for, and what comes back. */
typedef struct mac_rcv {
    uint32_t name;
    uint64_t opt;
    uint64_t buf;
    uint32_t size;
    uint32_t trailer;
    int64_t timeout_ns;
    uint32_t seqno;
    uint64_t context;
    bool kernel;
    uint32_t need;
    uint32_t recv_name;
} mac_rcv;

/**
 * @brief The receive half of mach_msg (ipc_mqueue_receive, ipc_kmsg_copyout): the first message on the receive right
 * or port set r->name, waiting up to r->timeout_ns, with its rights put into the space and the header turned round as
 * a receiver sees it. 0 with *out filled; MACH_RCV_TOO_LARGE with r->need and r->recv_name and the message left queued
 * when MACH_RCV_LARGE asked for it, else with only the bare header in *out (the rest destroyed); or another
 * MACH_RCV error.
 */
uint32_t mac_ipc_msg_receive(mac_rcv *r, mac_msg *out);

/**
 * @brief mach_port_request_notification in the space: a port-destroyed (69), no-senders (70), send-possible (66) or
 * dead-name (72) request on name, sent to the send-once right notify (taken already; 0 for none). On success the
 * request holds notify and *previous is the send-once right it replaced (port 0 for none); on failure notify is
 * still the caller's.
 */
int32_t mac_ipc_request_notification(uint32_t name, int32_t id, uint32_t sync, mac_right notify, mac_right *previous);

/** @brief The threads blocked in a send or receive now. */
uint32_t mac_msg_waiters(void);

/** @brief The names and types of every right in the space in index order, at most max of them; the total count. */
uint32_t mac_ipc_names(uint32_t *names, uint32_t *types, uint32_t max);

/** @brief The table size and the entries in use, as mach_port_space_basic_info counts them. */
void mac_ipc_space_basic(uint32_t *size, uint32_t *inuse);

/** @brief Fills at most max rows of the table (index 0 first, as xnu's mach_port_space_info); the table size. */
uint32_t mac_ipc_space_table(mac_ipc_name_info *out, uint32_t max);

/** @brief The receive-right names of the port set pset, sorted, at most max of them; *count is the total. */
int32_t mac_ipc_set_members(uint32_t pset, uint32_t *names, uint32_t max, uint32_t *count);

int32_t mac_ipc_set_mscount(uint32_t name, uint32_t mscount);
int32_t mac_ipc_set_seqno(uint32_t name, uint32_t seqno);
int32_t mac_ipc_get_context(uint32_t name, uint64_t *context);
int32_t mac_ipc_set_context(uint32_t name, uint64_t context);
int32_t mac_ipc_swap_guard(uint32_t name, uint64_t old_guard, uint64_t new_guard);
int32_t mac_ipc_get_srights(uint32_t name, uint32_t *srights);
int32_t mac_ipc_set_attributes(uint32_t name, int32_t flavor, const uint32_t *info, uint32_t count);
int32_t mac_ipc_assert_attributes(uint32_t name, int32_t flavor, const uint32_t *info, uint32_t count);

/** @brief What ipc_port_translate_receive answers for name: 0 when it denotes a live receive right. */
int32_t mac_ipc_receive_kr(uint32_t name);

/** @brief mach_port_peek's lookup: the message with sequence number *seqno (0: the first queued) on receive right
 * name; *seqno becomes its number. */
int32_t mac_ipc_peek(uint32_t name, uint32_t *seqno, mac_ipc_peeked *out);

/** @brief The kernel object kind behind the send or receive right name, as mach_port_kobject looks it up. */
int32_t mac_ipc_kobject_kind(uint32_t name, mac_ko *ko);

/** @brief Takes the right name with disposition msgt out of the space into r, as a message port descriptor does. */
int32_t mac_ipc_copyin(uint32_t name, uint32_t msgt, mac_right *r);

/** @brief Puts r into the space under name, as mach_port_insert_right does; on failure r is destroyed. */
int32_t mac_ipc_copyout_name(mac_right r, uint32_t name);

/** @brief Puts r into the space under the name it merges with or a new one and returns it, as a received port
 * descriptor is: 0 for no right, 0xffffffff for a dead one. */
uint32_t mac_ipc_copyout(mac_right r);

/** @brief Destroys a right in flight, as destroying the message that carries it does. */
void mac_ipc_right_drop(mac_right r);

/** @brief Answers mach_port routine id (3200 to 3242) sent to the task port in the request buf of len bytes; the
 * reply is written in place and its size returned. rcv is the receive size: a reply that will not fit hands out
 * nothing, as the kernel destroys a reply too large to receive. A request whose descriptors cannot be taken fails
 * the send: *mr is the mach_msg error and nothing is answered. */
uint32_t mac_mig_port(uint8_t *buf, uint32_t len, uint32_t local, int32_t id, uint32_t rcv, uint32_t *mr);

/** @brief Another send right to the port of the send right r (a copy-send of a right the kernel holds); a dead right
 * stays dead, anything but a send right gives none. */
mac_right mac_ipc_right_copy(mac_right r);

/** @brief The kernel object kind and id of the port the right r is to, MAC_KO_NONE for a task's port or a dead one. */
mac_ko mac_ipc_right_kobject(mac_right r, uint64_t *id);

/** @brief Whether the port of r is still alive (its receiver has not gone). */
bool mac_ipc_right_live(mac_right r);

/** @brief Send rights to the dyld notification ports the task registered (3456) that are still alive, at most max of
 * them (the dead ones are forgotten); the total. And a new send right to the task's special port which. */
uint32_t mac_task_dyld_notify(mac_right *out, uint32_t max);
mac_right mac_task_special(uint32_t which);

/** @brief mach_vm_reclaim_update_kernel_accounting (trap 63) against the task's deferred reclamation ring
 * (mig_vm.c): KERN_NOT_FOUND without one, else the bytes reclaimed and the next sampling deadline. */
int32_t mac_vm_reclaim_account(uint64_t *bytes, uint64_t *deadline);

/** @brief The Mach traps without a home of their own (mach_misc.c). */
uint64_t mac_t_dyld_notify_get(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_activity_id(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_task_name_for_pid(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_task_for_pid(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_pid_for_task(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_macx(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_macx_swapoff(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_pfz_exit(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_reclaim_account(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_debug_port_for_pid(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_iokit_user_client(rl_ctx *c, const uint64_t a[8]);

/** @brief An opaque nonzero tag for the port of r (0 for none or dead), as exception_handler_info_t gives a port. */
uint32_t mac_ipc_right_tag(mac_right r);

/** @brief Ends the port of the send right r (every right to it becomes a dead name) and drops r. */
void mac_ipc_right_kill(mac_right r);

/** @brief The task and thread routines forget the rights they hold, as the space they belong to is emptied. */
void mac_mig_task_forget(void);
void mac_mig_thread_forget(void);

/** @brief mach_reply_port: a new receive right, or 0. */
uint32_t mac_ipc_reply_port(void);

/** @brief thread_get_special_reply_port: a new special reply port (receive and one send right) bound to the calling
 * thread in place of its previous one, or 0. */
uint32_t mac_ipc_special_reply_port(void);

/** @brief Whether name denotes a send right to the calling task's own port (the target every _kernelrpc trap
 * checks). */
bool mac_ipc_is_self_task(uint32_t name);

/** @brief A new send right to the kernel port the space names name: the name it ends up under (urefs + 1 when the
 * space already holds one), 0 when name is no send right to a kernel port. */
uint32_t mac_ipc_copyout_kernel_send(uint32_t name);

/** @brief The port traps (mach_traps.c), each as the trap table calls it. */
uint64_t mac_t_port_allocate(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_port_deallocate(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_port_mod_refs(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_port_move_member(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_port_insert_right(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_port_insert_member(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_port_extract_member(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_port_construct(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_port_destruct(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_port_get_attributes(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_port_guard(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_port_unguard(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_port_type(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_reply_port(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_special_reply_port(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_task_self(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_thread_self(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_host_self(rl_ctx *c, const uint64_t a[8]);

/** @brief The message traps (mach_msg.c). */
uint64_t mac_t_mach_msg(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_mach_msg_overwrite(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_port_request_notification(rl_ctx *c, const uint64_t a[8]);

/** @brief Answers mach_vm routine id (4800 to 4829) or vm_map routine id (3800 to 3833) sent to a port of kind ko
 * (mig_vm.c); a port that is no task gets KERN_INVALID_ARGUMENT; *mr as mac_mig_port's. */
uint32_t mac_mig_vm(uint8_t *buf, uint32_t len, uint32_t local, int32_t id, uint32_t rcv, mac_ko ko, uint32_t *mr);

/** @brief Empties mig_vm.c's state (the deferred reclamation ring), as a new process has none. */
void mac_mig_vm_reset(void);

/** @brief Answers task routine id (3400 to 3465) sent to a port of kind ko (object kid) in the request buf of len
 * bytes, written in place (a port that is no task gets KERN_INVALID_ARGUMENT, as its conversion fails); *mr as
 * mac_mig_port's. */
uint32_t mac_mig_task(uint8_t *buf, uint32_t len, uint32_t local, int32_t id, uint32_t rcv, mac_ko ko, uint64_t kid,
                      uint32_t *mr);

/** @brief Answers thread_act routine id (3600 to 3633) sent to a port of kind ko (object kid) by the thread of c. */
uint32_t mac_mig_thread(rl_ctx *c, uint8_t *buf, uint32_t len, uint32_t local, int32_t id, uint32_t rcv, mac_ko ko,
                        uint64_t kid, uint32_t *mr);

/** @brief The calling thread's port name (thread_self_trap): a new user reference to it. */
uint32_t mac_thread_self_name(void);

/**
 * @brief A new thread of the task run by runtime thread t (bsdthread_create's and the workqueue's): its entry with a
 * fresh thread port, one send right to which goes into the space under *name; *object is the port's object id. A
 * suspended thread starts with a suspend count of 1 and parks at its first safe point until thread_resume. False when
 * the table or the space is full.
 */
bool mac_thread_adopt(struct rl_thread *t, bool suspended, uint32_t *name, uint64_t *object);

/** @brief The adopted thread of object ended: its entry goes and every right to its port becomes a dead name. */
void mac_thread_release(uint64_t object);

/** @brief A trap begins on the calling thread: its context is whole until mac_thread_point lets it go, resuming at
 * resume. */
void mac_thread_enter(rl_ctx *c, uint64_t resume);

/**
 * @brief The calling thread's safe point (every trap return and lifted safe point, from mac_signal_check): it parks
 * while it or the task is suspended or another thread holds it; *moved and *resume give a new pc a thread_set_state
 * asked for. RL_OK, or the RL_PENDING code that ends the thread (or the process, for its last thread) after a
 * thread_terminate of itself.
 */
int mac_thread_point(rl_ctx *c, uint64_t *resume, bool *moved);

/** @brief mach_msg2 to a kernel port: the MIG routines the layer answers (mig.c). */
uint64_t mac_mig_msg2(rl_ctx *c, const uint64_t a[8]);

/** @brief mk_timer_create in the space: a new receive right whose port is a timer the kernel holds a send right to
 * (mk_timer.c); *serial names the timer for the calls below. 0 when the space is full. */
uint32_t mac_ipc_timer_create(uint64_t *serial);
/** @brief The timer serial of the receive right name: KERN_INVALID_NAME, KERN_INVALID_RIGHT for no receive right,
 * KERN_INVALID_ARGUMENT for a port that is no timer, as mk_timer's traps check. */
int32_t mac_ipc_timer_lookup(uint32_t name, uint64_t *serial);
/** @brief The timer serial expires: its port gets the expiry message (48 bytes, id 0, sent with the kernel's send
 * right) unless the one before it is still queued. false when the timer's port is gone. */
bool mac_ipc_timer_fire(uint64_t serial);
/** @brief A message from the kernel to the right r (consumed): id, and blen bytes after the header. */
void mac_ipc_kernel_msg(mac_right r, int32_t id, const void *body, uint32_t blen);
/** @brief Whether the rights a and b are to the same live port. */
bool mac_ipc_right_same(mac_right a, mac_right b);

/** @brief The timer layer (mach_timer.c) forgets the timer serial whose port went, and every timer and alarm when the
 * space is emptied. */
void mac_timer_gone(uint64_t serial);
void mac_timer_forget(void);
/** @brief clock_alarm's pending alarm: at abs (mach_absolute_time units) the right r gets the reply message
 * (mig_clock.c builds it) for an alarm of type. false when no alarm can be kept. */
bool mac_timer_alarm(uint64_t abs, mac_right r, uint32_t type);
/** @brief Sends clock_alarm's reply (clock_alarm_reply, id 3125107) to r: code, alarm type and the system clock's time. */
void mac_clock_alarm_reply(mac_right r, int32_t code, uint32_t type);
/** @brief mach_absolute_time now, and units of it as nanoseconds and back (24 MHz on arm64, nanoseconds on x86_64). */
uint64_t mac_abs_now(void);
uint64_t mac_abs_to_ns(uint64_t abs);
uint64_t mac_ns_to_abs(uint64_t ns);
/** @brief Sleeps the calling host thread until mach_absolute_time reaches abs. */
void mac_sleep_until(uint64_t abs);

/** @brief Answers mach_host (200 to 235), processor (3000 to 3005) and processor_set (4000 to 4010) routine id sent
 * to a port of kind ko (mig_host.c); *mr as mac_mig_port's. */
uint32_t mac_mig_host(uint8_t *buf, uint32_t len, uint32_t local, int32_t id, uint32_t rcv, mac_ko ko, uint64_t kid,
                      uint32_t *mr);
/** @brief mig_host.c forgets the ports and registrations it holds, as the space is emptied. */
void mac_mig_host_forget(void);
/** @brief Answers clock (1000 to 1002) and clock_priv (1200, 1201) routine id (mig_clock.c). */
uint32_t mac_mig_clock(uint8_t *buf, uint32_t len, uint32_t local, int32_t id, uint32_t rcv, mac_ko ko, uint64_t kid,
                       uint32_t *mr);
/** @brief Answers semaphore routine id (617200 to 617206) as the Mac, which serves none of them (sem.c). */
uint32_t mac_mig_semaphore(uint8_t *buf, uint32_t len, uint32_t local, int32_t id, uint32_t rcv, uint32_t *mr);

/** @brief The time and scheduling traps (mach_timer.c, mig_clock.c, sem.c). */
uint64_t mac_t_swtch_pri(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_swtch(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_thread_switch(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_clock_sleep(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_wait_until(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_timer_create(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_timer_destroy(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_timer_arm(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_timer_cancel(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_timer_arm_leeway(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_sem_signal_thread(rl_ctx *c, const uint64_t a[8]);

/** @brief The voucher layer (mach_voucher.c): host_create_mach_voucher of the n recipe bytes r into a send right
 * (port 0 for an empty list, MACH_VOUCHER_NULL); the traps 70 and 72; the mach_voucher routines (5400 to 5404) sent to a
 * port of kind ko; the voucher a message carries, taken from the sender's name as a copy-send (-1 for a name that is no
 * voucher); forgetting
 * every voucher when the space is emptied. */
int32_t mac_voucher_create(const uint8_t *r, uint32_t n, mac_right *out);
uint64_t mac_t_voucher_create(rl_ctx *c, const uint64_t a[8]);
uint64_t mac_t_voucher_extract(rl_ctx *c, const uint64_t a[8]);
uint32_t mac_mig_voucher(uint8_t *buf, uint32_t len, uint32_t local, int32_t id, uint32_t rcv, mac_ko ko, uint64_t kid,
                         uint32_t *mr);
int32_t mac_voucher_take(uint32_t name, mac_right *out);
void mac_voucher_forget(void);

/** @brief The eventlink layer (mig_eventlink.c): the mach_eventlink routines (716200 to 716203) sent to a port of
 * kind ko (bits: the request's header bits, for the destination's disposition), and forgetting every eventlink. */
uint32_t mac_mig_eventlink(rl_ctx *c, uint8_t *buf, uint32_t len, uint32_t local, int32_t id, uint32_t rcv, uint32_t bits,
                           uint32_t remote, mac_ko ko, uint64_t kid, uint32_t *mr);
void mac_eventlink_forget(void);

/** @brief The host_priv (400 to 425), host_security (600, 601) and task_access (27000 to 27002) routines, sent to any
 * kernel port (mig_priv.c). */
uint32_t mac_mig_priv(uint8_t *buf, uint32_t len, uint32_t local, int32_t id, uint32_t rcv, uint32_t *mr);

/** @brief The recovery address of the restartable range the pc is strictly inside (0 for none), and forgetting the
 * registered ranges with the space (mig.c). */
uint64_t mac_rr_lookup(uint64_t pc);
void mac_rr_forget(void);

/** @brief task_restartable_ranges_synchronize's work (mig_thread.c): every other thread is held until its context is
 * whole, reset to its range's recovery point when its pc is inside one, and let go; KERN_ALREADY_WAITING while another
 * call is doing it. */
int32_t mac_thread_restart_ranges(void);

/**
 * @brief A routine the kernel calls on a user port and waits for, as mach_msg_rpc_from_kernel does (the exception
 * upcalls): message id to the send right dest, carrying the send rights ports as port descriptors and blen bytes of
 * body, with a send-once reply right to a port only the kernel receives on. It is queued like any message (a kevent
 * watching the port sees it) and the calling thread waits for the reply. 0 with the reply's bytes after its header in
 * reply (at most cap, *rlen the whole count); MAC_KERN_FAILURE when dest is no live port a task receives on;
 * MIG_SERVER_DIED (-308) when the reply right was destroyed unanswered; MIG_REPLY_MISMATCH (-301) for a reply of
 * another id. dest and ports are consumed.
 */
int32_t mac_ipc_kernel_rpc(mac_right dest, int32_t id, const mac_right *ports, uint32_t nports, const void *body,
                           uint32_t blen, uint8_t *reply, uint32_t cap, uint32_t *rlen);

/** @brief The calling thread's (or the task's) action for exception type: a new send right to its port (port 0 when
 * none is set, a right to a dead port when its receiver went), its behavior and flavor; false for none. */
bool mac_thread_exc_action(int type, mac_right *port, int32_t *behavior, int32_t *flavor);
bool mac_task_exc_action(int type, mac_right *port, int32_t *behavior, int32_t *flavor);

/** @brief A new send right to the calling thread's port, and its thread id (thread_identifier_info's). */
mac_right mac_thread_self_port(uint64_t *tid);

/** @brief A new send right to a task identity token of the task (task_create_identity_token's). */
mac_right mac_task_id_token(void);

/**
 * @brief The calling thread's state of flavor as an exception message carries it (thread_getstatus_to_user), into w
 * (room for 1296 words, zeroed) with *n words; or, with set, the state w of *n words a handler's reply gives back
 * (thread_setstatus_from_user), a new pc taking effect when the thread leaves the exception. The thread must be inside
 * mac_thread_enter, its pc there being where it resumes. A kern_return_t.
 */
int32_t mac_thread_exc_state(rl_ctx *c, bool set, int32_t flavor, uint32_t *w, uint32_t *n);

/** @brief A fault the CPU raised in guest code, as the BSD signal xnu turns it into (ux_exception): the signal, its
 * si_code and si_addr, the pc it happened at, and the exception state the signal frame's context and the exception
 * state flavor carry (arm64: the syndrome in esr; x86_64: the trap number in esr and the page-fault error code in err;
 * both: the fault address, far or faultvaddr, in fault_addr). */
typedef struct mac_fault {
    int sig;
    int32_t code;
    uint64_t addr;
    uint64_t pc;
    uint32_t esr;
    uint32_t err;
    uint64_t fault_addr;
} mac_fault;

/** @brief Delivers the signal of f to the handler the program installed for it (signal.c), resuming at f->pc after it;
 * -1 when it has none, ignores it or blocks it. */
int mac_signal_fault(rl_ctx *c, const mac_fault *f);

/**
 * @brief exception_triage for a fault of the calling thread (mach_exc.c): exception type with code and subcode goes to
 * the thread's exception port, then the task's, each with its behavior; the first handler that answers KERN_SUCCESS
 * resumes the thread (at the pc its state now holds). With none, the signal f goes to the program's handler. The
 * status for lifted code (a redirect), or -1 when nothing took the fault (the caller's stop report ends the process).
 */
int mac_exc_raise(rl_ctx *c, int type, int64_t code, int64_t subcode, const mac_fault *f);

#if defined(RL_MAC_X64)
/** @brief A trap of lifted x86-64 code raised as the Mac raises it (mach_exc.c): INT3 (soft, vector 3) is
 * EXC_BREAKPOINT with EXC_I386_BPT and SIGTRAP TRAP_BRKPT, #UD (6) EXC_BAD_INSTRUCTION with EXC_I386_INVOP and SIGILL
 * ILL_ILLOPC, #DE (0) EXC_ARITHMETIC with EXC_I386_DIV and SIGFPE FPE_INTDIV; -1 for any other or when nothing took it. */
int mac_x64_fault(rl_ctx *c, uint32_t vector, bool soft);
#else
/** @brief BRK #imm outside xnu's fatal range raised as the Mac raises it (mach_exc.c): EXC_BREAKPOINT with
 * EXC_ARM_BREAKPOINT and the pc, SIGTRAP; -1 when nothing took it. */
int mac_breakpoint(rl_ctx *c, uint32_t imm);
#endif

/** @brief Installs the fault hooks (mach_exc.c): the host fault hook that takes a guest memory fault in lifted code out
 * of the signal handler to mac_exc_run, and on arm64 the hook that raises UDF and misaligned accesses. */
void mac_exc_install(void);

/**
 * @brief Runs the calling guest thread from pc with run (rl_call_guest or rl_x64_start_guest) as mac_exc_run's caller
 * would, but a host fault of lifted code on guest memory comes back here out of the signal handler and is raised as
 * EXC_BAD_ACCESS (mach_exc.c), the run going on where its handler or the signal leaves the thread. Its status.
 */
int mac_exc_run(rl_ctx *c, uint64_t pc, int (*run)(rl_ctx *c, uint64_t pc));

/** @brief Whether a sigreturn through the frame at uc to pc goes back to a memory fault mac_exc_run gave that signal
 * handler, which relift cannot run again (it knows the lifted piece, not the instruction): the stop report is then
 * made and c's run ends. */
bool mac_exc_retry(rl_ctx *c, uint64_t uc, uint64_t pc);

/**
 * @brief EXC_GUARD of the calling thread with code and subcode (xnu's thread_guard_violation, delivered at the trap's
 * return): to the thread's port for the type, then the task's, whatever they answer; the caller then ends the process
 * as the Mac does (SIGKILL). Nothing when no thread is bound or no port takes EXC_GUARD.
 */
void mac_exc_guard(uint64_t code, uint64_t subcode);

/** @brief A mach_msg2 send without exactly one control-flow integrity option, as the Mac ends it (oracle by the sibling
 * lane, Mac14,3): EXC_GUARD kGUARD_EXC_INVALID_OPTIONS (code 0x2000000300000000) with the options' low 40 bits and the
 * kernel's MACH64_MACH_MSG2 and user-call bits as subcode, then SIGKILL; under Rosetta the kill comes with no
 * message. */
void mac_ipc_guard_options(uint64_t opt);

/** @brief How many threads the task has (task_threads' count). */
uint32_t mac_thread_count(void);

/** @brief The table index of the calling thread's entry (its thread port's kernel object), UINT64_MAX for none. */
uint64_t mac_thread_self_kid(void);

#endif