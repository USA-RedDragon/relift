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

#endif