/**
 * @file mhost_k.h
 * @brief The helpers mhost_k_posix.c gives the POSIX hosts' kqueue files (mhost_k_linux.c): a descriptor's kind as
 * the filters tell them apart and its state measured the POSIX way; the one the Linux file gives back, a socket's
 * unsent bytes; and the hold mhost_k_win.c gives mhost_win.c around a call on a watched pipe.
 */
#ifndef RL_MACOS_MHOST_K_H
#define RL_MACOS_MHOST_K_H

#include "mhost.h"

/** @brief The MH_KT_* kind of host descriptor fd; the negative Darwin errno EINVAL for one no filter takes. */
int64_t mhk_type(int fd, uint32_t *type);
/** @brief mh_kset_probe measured from fstat, FIONREAD, poll and the socket options. */
int64_t mhk_probe_posix(int fd, int kind, int64_t lowat, mh_kstate *out);
/** @brief The bytes a socket has queued and not yet sent (0 where the host does not say). */
int64_t mhk_sock_outq(int fd);
/** @brief On Windows (mhost_k_win.c): holds every readiness set and ends their pending reads on fd's pipe, which
 * Windows would otherwise let finish before any other call on that pipe; true when it held, to be ended with
 * mhk_win_release once the call is done. */
bool mhk_win_hold(int fd);
/** @brief Arms the reads mhk_win_hold ended again and releases the sets. */
void mhk_win_release(void);
/** @brief On Windows: tells the readiness sets that the process wrote to file fd, or (fd negative) changed a file by
 * path, so their file watches look again on the next take. */
void mhk_win_touched(int fd);

#endif
