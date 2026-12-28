/**
 * @file mhost.h
 * @brief The host calls the macOS layer makes, one function per operation, so the layer's files never name a host API
 * (as guests/linux/hostio.h does for the Linux layer). Each takes and gives Darwin values: open flags, mode bits,
 * directory entry types and mount flags as a Mac's headers number them, and returns a value or the negative Darwin
 * errno. mhost_posix.c serves the calls every POSIX host has (Linux, Android, macOS, iOS); mhost_linux.c (Linux and
 * Android) and mhost_darwin.c (macOS and iOS) the ones that differ; mhost_win.c Windows. An operation a host cannot
 * give yet answers -ENOSYS and is named once (mh_unsupported), never a guessed value.
 *
 * The mh_native_* calls are the Mac's own system calls on a Mac host, so the guest gets the host's answer byte for
 * byte (getfsstat, getattrlist, getattrlistbulk, getdirentries64, fstatfs); elsewhere they answer MH_NOT_NATIVE and
 * the layer builds the record from the other calls (fs.c).
 */
#ifndef RL_MACOS_MHOST_H
#define RL_MACOS_MHOST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief The descriptor that means the working directory in the calls that take a directory. */
#define MH_CWD (-100)
/** @brief What an mh_native_* call answers on a host that is not a Mac. */
#define MH_NOT_NATIVE INT64_MIN
/** @brief Darwin's ENOSYS. */
#define MH_ENOSYS 78

/** @brief Darwin's open flags the layer passes on. */
enum {
    MH_O_WRONLY = 0x1,
    MH_O_RDWR = 0x2,
    MH_O_NONBLOCK = 0x4,
    MH_O_APPEND = 0x8,
    MH_O_NOFOLLOW = 0x100,
    MH_O_CREAT = 0x200,
    MH_O_TRUNC = 0x400,
    MH_O_EXCL = 0x800,
    MH_O_DIRECTORY = 0x100000,
};

/** @brief Darwin's mount flags (struct statfs f_flags). */
enum {
    MH_MNT_RDONLY = 0x1,
    MH_MNT_NOEXEC = 0x4,
    MH_MNT_NOSUID = 0x8,
    MH_MNT_NODEV = 0x10,
    MH_MNT_LOCAL = 0x1000,
    MH_MNT_ROOTFS = 0x4000,
    MH_MNT_DONTBROWSE = 0x100000,
    MH_MNT_NOATIME = 0x10000000,
};

/** @brief A file's status: Darwin's mode bits (the type in 0170000), times as seconds and nanoseconds. */
typedef struct mh_file {
    uint64_t dev;
    uint64_t ino;
    uint64_t rdev;
    uint64_t size;
    uint64_t blocks;
    uint32_t mode;
    uint32_t nlink;
    uint32_t uid;
    uint32_t gid;
    uint32_t blksize;
    int64_t atime[2];
    int64_t mtime[2];
    int64_t ctime[2];
    int64_t btime[2];
    uint32_t flags;
} mh_file;

/** @brief A volume: where it is mounted, from what, its type and Darwin flags, its fsid and its sizes. */
typedef struct mh_volume {
    char on[1024];
    char from[1024];
    char type[16];
    uint32_t flags;
    uint32_t subtype;
    uint32_t fsid0;
    uint32_t fsid1;
    uint32_t bsize;
    uint64_t blocks;
    uint64_t bfree;
    uint64_t bavail;
    uint64_t files;
    uint64_t ffree;
} mh_volume;

/** @brief A directory entry: its inode, the position after it, its type (DT_* as Darwin numbers them) and name. */
typedef struct mh_dirent {
    uint64_t ino;
    int64_t next;
    uint8_t type;
    char name[256];
} mh_dirent;

/** @brief This process's identity as struct proc_bsdshortinfo holds it; flags are the pbsi_flags (P_LP64...). */
typedef struct mh_identity {
    uint32_t pid;
    uint32_t ppid;
    uint32_t pgrp;
    uint32_t sid;
    uint32_t ruid;
    uint32_t euid;
    uint32_t suid;
    uint32_t rgid;
    uint32_t egid;
    uint32_t sgid;
    uint32_t flags;
} mh_identity;

/** @brief Names an operation this host cannot give yet, once; -ENOSYS. */
int64_t mh_unsupported(const char *what);

/** @brief Opens path (relative to dir, a host descriptor or MH_CWD) with Darwin flags and mode; the host descriptor. */
int64_t mh_open(int dir, const char *path, uint32_t flags, uint32_t mode);
/** @brief Closes a host descriptor. */
int64_t mh_close(int fd);
/** @brief read(2). */
int64_t mh_read(int fd, void *buf, size_t n);
/** @brief write(2). */
int64_t mh_write(int fd, const void *buf, size_t n);
/** @brief pread(2). */
int64_t mh_pread(int fd, void *buf, size_t n, uint64_t off);
/** @brief lseek(2); whence 0, 1, 2 as on every host. */
int64_t mh_lseek(int fd, int64_t off, int whence);
/** @brief fstat(2). */
int64_t mh_fstat(int fd, mh_file *st);
/** @brief fstatat(2) relative to dir; nofollow stats a symbolic link itself. */
int64_t mh_stat(int dir, const char *path, bool nofollow, mh_file *st);
/** @brief faccessat(2) relative to dir with mode R_OK 4, W_OK 2, X_OK 1. */
int64_t mh_access(int dir, const char *path, int mode);
/** @brief chdir(2). */
int64_t mh_chdir(const char *path);
/** @brief fchdir(2). */
int64_t mh_fchdir(int fd);
/** @brief Whether fd is a terminal. */
bool mh_isatty(int fd);
/** @brief The absolute path, symbolic links resolved, of the file open at fd. */
int64_t mh_fd_path(int fd, char *buf, size_t n);
/** @brief realpath(3). */
int64_t mh_realpath(const char *path, char *buf, size_t n);

/** @brief pwrite(2). */
int64_t mh_pwrite(int fd, const void *buf, size_t n, uint64_t off);

/** @brief renameatx_np's flags (Darwin's values): exchange the two names, or fail with EEXIST when the target exists. */
enum {
    MH_RENAME_SWAP = 0x2,
    MH_RENAME_EXCL = 0x4,
};

/** @brief renameat(2) from fromdir's path to todir's path, with MH_RENAME_* flags (renameatx_np, renameat2). */
int64_t mh_rename(int fromdir, const char *from, int todir, const char *to, uint32_t flags);
/** @brief fchmodat(2); nofollow changes a symbolic link itself. */
int64_t mh_chmod(int dir, const char *path, uint32_t mode, bool nofollow);
/** @brief fchmod(2). */
int64_t mh_fchmod(int fd, uint32_t mode);
/** @brief fchownat(2); an id of 0xffffffff leaves that id; nofollow changes a symbolic link itself. */
int64_t mh_chown(int dir, const char *path, uint32_t uid, uint32_t gid, bool nofollow);
/** @brief fchown(2). */
int64_t mh_fchown(int fd, uint32_t uid, uint32_t gid);
/** @brief linkat(2); follow links to what a symbolic link names instead of the link. */
int64_t mh_link(int fromdir, const char *from, int todir, const char *to, bool follow);
/** @brief unlinkat(2); rmdir removes an empty directory. A directory without rmdir answers EPERM, as on the Mac. */
int64_t mh_unlink(int dir, const char *path, bool rmdir);
/** @brief readlinkat(2): the length, the bytes unterminated. */
int64_t mh_readlink(int dir, const char *path, char *buf, size_t n);
/** @brief symlinkat(2): a link at dir's path naming target. */
int64_t mh_symlink(const char *target, int dir, const char *path);
/** @brief mkdirat(2). */
int64_t mh_mkdir(int dir, const char *path, uint32_t mode);
/** @brief mknodat(2) with Darwin's mode (type bits included); a FIFO is mkfifoat. */
int64_t mh_mknod(int dir, const char *path, uint32_t mode, uint32_t dev);

/** @brief getsid(2) of pid (0: this process); the session id. */
int64_t mh_getsid(uint32_t pid);
/** @brief The effective user and group ids of process pid (mhost_b_*.c); -ESRCH when there is no such process. */
int64_t mh_pid_ids(uint32_t pid, uint32_t *uid, uint32_t *gid);
/** @brief The share of the host's memory that is available, in percent, as xnu's memorystatus_level counts it. */
int64_t mh_memory_level(void);
/** @brief The CPU time the calling thread has used, user and system, in nanoseconds. */
int64_t mh_thread_cpu_ns(void);

/** @brief The host kernel's clock discipline, as ntp_gettime and ntp_adjtime read it (Darwin's struct timex fields
 * and units; status bits are numbered alike on every NTP kernel model). */
typedef struct mh_ntp {
    int64_t sec;
    int64_t nsec;
    int64_t offset;
    int64_t freq;
    int64_t maxerror;
    int64_t esterror;
    int64_t constant;
    int64_t precision;
    int64_t tolerance;
    int64_t tai;
    int32_t status;
} mh_ntp;

/** @brief Reads the host's clock discipline without changing it; the time state (TIME_OK 0 to TIME_ERROR 5). */
int64_t mh_ntp_read(mh_ntp *out);

/** @brief The host's load averages over 1, 5 and 15 minutes (mhost_m_*.c). */
int64_t mh_load_avg(double out[3]);
/** @brief CPU time per host CPU in hundredths of a second, user, system, idle and nice at ticks[4 * i], for at most
 * max CPUs; the host's CPU count. */
int64_t mh_cpu_ticks(uint64_t *ticks, uint32_t max);

/** @brief The host's memory as vm_statistics64 counts it: the page queues in bytes, the events in counts (0 for what
 * the host does not count). */
typedef struct mh_vmstat {
    uint64_t free, active, inactive, wired, speculative, purgeable, throttled, external, internal, compressor;
    uint64_t zero_fill, reactivations, pageins, pageouts, faults, cow_faults, lookups, hits, purges;
    uint64_t decompressions, compressions, swapins, swapouts, uncompressed, swapped;
} mh_vmstat;

/** @brief Fills out with the host's memory counters. */
int64_t mh_vm_stats(mh_vmstat *out);

#if defined(__linux__)
/** @brief Parses the name, source, type and flags of one Linux mountinfo record. */
bool mh_linux_mountinfo(const char *line, mh_volume *out);
#endif

/** @brief The host's mounted volumes, at most max; how many. */
int64_t mh_volumes(mh_volume *v, size_t max);
/** @brief The volume that holds host path path (the longest mount point above its real path). */
int64_t mh_volume_at(const char *path, mh_volume *out);
/** @brief The UUID of the volume whose device is dev, all zero when it has none. */
int64_t mh_volume_uuid(uint64_t dev, uint8_t out[16]);

/** @brief Up to max entries of the directory open at fd, from its position, which moves past them; 0 at the end. */
int64_t mh_dir_read(int fd, mh_dirent *e, size_t max);
/** @brief The directory's position. */
int64_t mh_dir_tell(int fd);
/** @brief Moves the directory to pos, a position mh_dir_tell or an entry's next gave. */
int64_t mh_dir_seek(int fd, int64_t pos);

/** @brief This process's id; every host has one. */
uint32_t mh_pid(void);
/** @brief This process's identity. */
int64_t mh_ids(mh_identity *out);
/** @brief The user and system CPU time, in microseconds, of the process or of the calling thread. */
int64_t mh_cpu_times(bool thread, uint64_t *user_us, uint64_t *sys_us);

/** @brief What a kqueue watches on the host (mhost_k_*.c): a descriptor's readability or writability, a file's
 * changes (Darwin's NOTE_* vnode bits) or a process's exit. */
enum {
    MH_K_READ = 1,
    MH_K_WRITE = 2,
    MH_K_VNODE = 3,
    MH_K_PROC = 4,
};

/** @brief The kinds of descriptor a readiness probe tells apart, as xnu's filters treat them differently. */
enum {
    MH_KT_FILE = 1,
    MH_KT_PIPE = 2,
    MH_KT_SOCKET = 3,
    MH_KT_TTY = 4,
};

/** @brief A descriptor's state now as xnu's read or write filter reports it: whether it fires, its data (bytes to
 * read, or room to write), whether the other end has gone (EV_EOF) and the socket error that comes with it. */
typedef struct mh_kstate {
    bool ready;
    bool eof;
    uint32_t type;
    uint32_t error;
    int64_t data;
} mh_kstate;

/** @brief One change a host readiness set reports: the key it was watched under, its kind, and for MH_K_VNODE the
 * Darwin NOTE_* bits, for MH_K_PROC NOTE_EXIT and the wait status in data. */
typedef struct mh_kev {
    uint64_t key;
    int32_t kind;
    uint32_t fflags;
    int64_t data;
} mh_kev;

/** @brief A host readiness set: the host's own event queue (epoll on Linux and Android, kqueue on macOS and iOS, a
 * polled list on Windows) and a wake that any thread can post. mh_kset_wait only blocks; the changes are collected
 * with mh_kset_take, which its caller serializes (with mh_kset_probe), so a change the host has seen is applied by
 * whichever thread holds the caller's lock and takes it, never lost between a wait and the lock. */
typedef struct mh_kset mh_kset;

/** @brief A new readiness set, NULL when the host gives none. */
mh_kset *mh_kset_new(void);
/** @brief Frees s and every watch in it. */
void mh_kset_free(mh_kset *s);
/** @brief Watches target (a host descriptor, or a pid for MH_K_PROC) for kind under key; fflags are the Darwin
 * NOTE_* bits asked for. Reads and writes are reported on each change (edge), not while the state lasts. 0, or the
 * negative Darwin errno xnu gives for that descriptor or process (EINVAL for a descriptor the filter does not take,
 * ESRCH for no such process, EACCES for an exit status the caller may not see). */
int64_t mh_kset_add(mh_kset *s, uint64_t key, int kind, int64_t target, uint32_t fflags);
/** @brief Stops the watch under key (made for kind and target). */
void mh_kset_del(mh_kset *s, uint64_t key, int kind, int64_t target);
/** @brief Blocks up to timeout_ns (negative: no limit) until the set may have changes to take, or a wake. */
void mh_kset_wait(mh_kset *s, int64_t timeout_ns);
/** @brief The changes the host has seen, at most max of them, without blocking. */
int64_t mh_kset_take(mh_kset *s, mh_kev *ev, int max);
/** @brief Posts n wakes: up to n threads in mh_kset_wait return. */
void mh_kset_wake(mh_kset *s, uint32_t n);
/** @brief The state of host descriptor fd for MH_K_READ or MH_K_WRITE with low-water mark lowat (0: the filter's
 * default); 0, or the negative Darwin errno xnu gives when the filter does not take the descriptor. */
int64_t mh_kset_probe(mh_kset *s, int fd, int kind, int64_t lowat, mh_kstate *out);
/** @brief Runs fn(arg) on a new detached host thread; 0 or the negative Darwin errno. */
int64_t mh_kthread(void (*fn)(void *), void *arg);

/** @brief getfsstat64 into size bytes at buf (NULL: the count). */
int64_t mh_native_getfsstat(void *buf, size_t size);
/** @brief fstatfs64 of fd into the 2168 bytes at buf. */
int64_t mh_native_fstatfs(int fd, void *buf);
/** @brief getattrlist of host path path with the 24-byte attrlist al. */
int64_t mh_native_getattrlist(const char *path, const void *al, void *buf, size_t size, uint64_t opts);
/** @brief fgetattrlist of fd. */
int64_t mh_native_fgetattrlist(int fd, const void *al, void *buf, size_t size, uint64_t opts);
/** @brief getattrlistbulk of the directory at fd; the entry count. */
int64_t mh_native_getattrlistbulk(int fd, const void *al, void *buf, size_t size, uint64_t opts);
/** @brief getdirentries64 of fd; bytes, the base at *base. */
int64_t mh_native_getdirentries(int fd, void *buf, size_t size, int64_t *base);

#endif
