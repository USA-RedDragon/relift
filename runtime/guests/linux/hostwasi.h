/**
 * @file hostwasi.h
 * @brief What the WASI host files share (hostio_wasi.c, hostfs2_wasi.c):
 * WASI has no way to ask a descriptor for its path, so the host layer notes
 * the absolute path of every descriptor it opens.
 */
#ifndef RL_LINUX_HOSTWASI_H
#define RL_LINUX_HOSTWASI_H

#if defined(__wasi__)

/** @brief The absolute path host descriptor fd was opened with, or NULL when it was not opened by hio_open. */
const char *hwasi_fd_path(int fd);

#endif

#endif
