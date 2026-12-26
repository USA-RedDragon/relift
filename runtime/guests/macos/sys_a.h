/**
 * @file sys_a.h
 * @brief The BSD system calls 0 to 249 that live outside bsd.c: descriptors (sys_a_fd.c) and the process's groups,
 * priority, resource use and limits (sys_a_proc.c), reached through mac_sys_a (sys_a.c).
 */
#ifndef RL_MACOS_SYS_A_H
#define RL_MACOS_SYS_A_H
#include "mac_priv.h"

struct mh_iov;
/** @brief A Darwin socket's state that sys_a_sock.c keeps beside the host socket. */
typedef struct mac_sock mac_sock;

/** @brief BSD call nr when this part of the layer answers it: 0 or the Darwin errno; -1 when it is not one of its. */
/** @brief Whether descriptor f is an open file system object (a vnode): not a pipe, socket or kqueue. */
static inline bool mac_fd_vnode(const mac_fd *f) { return f->dtype == MAC_DTYPE_VNODE && !f->kq; }
int mac_sys_a(rl_ctx *c, uint32_t nr, const uint64_t a[8], uint64_t r[2], int *pend);
/** @brief The lowest free guest descriptor at or above from, below the descriptor limit; -1 (EMFILE) when none. */
int mac_fd_alloc(int from);
int mac_fd_fcntl(mac_fd *f, uint32_t cmd, uint64_t arg, uint64_t r[2]);
/** @brief The number of descriptors the process may have open: MIN(RLIMIT_NOFILE, kern.maxfilesperproc). */
int mac_nofile(void);
/** @brief The soft limit of Darwin resource res (RLIMIT_CPU 0 to RLIMIT_NOFILE 8) the process has now. */
uint64_t mac_rlimit_cur(int res);
/** @brief The descriptor-table and file calls of sys_a_fd.c. */
int mac_sys_a_fd(rl_ctx *c, uint32_t nr, const uint64_t a[8], uint64_t r[2]);
/** @brief The process calls of sys_a_proc.c. */
int mac_sys_a_proc(uint32_t nr, const uint64_t a[8], uint64_t r[2]);
/** @brief The credential calls of sys_a_cred.c. */
int mac_sys_a_cred(uint32_t nr, const uint64_t a[8], uint64_t r[2]);
/** @brief The session's login name a privileged setlogin set; false when none was set. */
bool mac_login_name(char *buf, size_t n);
/** @brief The older stat, statfs, getfsstat, getdirentries and pathconf calls of sys_a_fs.c. */
int mac_sys_a_fs(uint32_t nr, const uint64_t a[8], uint64_t r[2]);
/** @brief The memory calls of sys_a_mem.c. */
int mac_sys_a_mem(uint32_t nr, const uint64_t a[8], uint64_t r[2]);
/** @brief The extended-attribute calls of sys_a_xattr.c. */
int mac_sys_a_xattr(uint32_t nr, const uint64_t a[8], uint64_t r[2]);
/** @brief The file flag, time, revoke and undelete calls of sys_a_file.c. */
int mac_sys_a_file(uint32_t nr, const uint64_t a[8], uint64_t r[2]);
/** @brief The working-directory path calls, fchmod, fchown and pwrite of sys_a_path.c. */
int mac_sys_a_path(uint32_t nr, const uint64_t a[8], uint64_t r[2]);
/** @brief The kernel-facing calls of sys_a_sys.c: tracing, time, mounts and the privileged administration calls. */
int mac_sys_a_sys(rl_ctx *c, uint32_t nr, const uint64_t a[8], uint64_t r[2]);
/** @brief The socket calls of sys_a_sock.c. */
int mac_sys_a_sock(rl_ctx *c, uint32_t nr, const uint64_t a[8], uint64_t r[2]);
/** @brief select (93) and poll (230) of sys_a_wait.c. */
int mac_sys_a_wait(uint32_t nr, const uint64_t a[8], uint64_t r[2]);
/** @brief A socket descriptor's readiness, MHS_* bits of mhost_a_sock.h, with xnu's connection state applied. */
uint32_t mac_sock_ready(mac_fd *f);
/** @brief Whether a socket descriptor's host handle can be waited on (not a fresh stream socket xnu never wakes). */
bool mac_sock_waitable(mac_fd *f);
/** @brief Closes a socket descriptor: its host handle and its share of the socket's state. */
void mac_sock_close(mac_fd *f);
/** @brief Takes another share of a socket descriptor's state for a duplicate of it. */
void mac_sock_hold(mac_fd *f);
/** @brief read/readv (write false) or write/writev of a socket descriptor, as soo_read/soo_write: SIGPIPE on EPIPE. */
int mac_sock_rw(mac_fd *f, bool write, const struct mh_iov *v, int n, uint64_t r[2]);
#endif
