/**
 * @file mnt.h
 * @brief The guest's mount table: mounts a guest makes live only in
 * relift's view of the guest file system (mnt.c). Until the guest first
 * mounts the table is inactive and path resolution is exactly as without
 * it; afterwards host_path maps each guest path through the deepest mount
 * that covers it. No call here mounts anything on the host.
 */
#ifndef RELIFT_LINUX_MNT_H
#define RELIFT_LINUX_MNT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief The kinds of mount. */
enum {
    LX_MNT_ROOT = 1,
    LX_MNT_HOST = 2,
    LX_MNT_BIND = 3,
    LX_MNT_TMPFS = 4,
};

#define LX_MNT_MAX 128
#define LX_MNT_ROOT_ID 0x80000001ull
#define LX_MNT_ROOT_OLD 21u

/** @brief The mount flags a mount keeps, as MS_ flags. */
enum {
    LX_MS_RDONLY = 1,
    LX_MS_NOSUID = 2,
    LX_MS_NODEV = 4,
    LX_MS_NOEXEC = 8,
    LX_MS_NOATIME = 1024,
    LX_MS_NODIRATIME = 2048,
    LX_MS_RELATIME = 1 << 21,
    LX_MS_STRICTATIME = 1 << 24,
};

/** @brief What a lookup through the table found: the mount and its effective flags (the mount's and its file system's). */
typedef struct lx_mnt_hit {
    uint64_t id;
    uint32_t old;
    uint32_t flags;
    uint8_t kind;
    bool at_root;
} lx_mnt_hit;

extern uint32_t *lx_mnt_on;

/** @brief Whether the guest has mounted anything: one relaxed load, the whole cost of the table on a path lookup while it is off. */
static inline bool lx_mnt_active(void) { return lx_mnt_on && __atomic_load_n(lx_mnt_on, __ATOMIC_RELAXED) != 0; }

/** @brief Makes the table's shared memory (fork shares it) and removes tmpfs backings a crashed run of the program left. */
bool lx_mnt_init(const char *program, int table, int registry);
void lx_mnt_backings(int *table, int *registry);

/** @brief In a forked child: one more process shares the table. */
void lx_mnt_forked(void);

/** @brief At process exit: the last process sharing the table removes the tmpfs backings. */
void lx_mnt_exit(void);

/** @brief The host path of absolute normalized guest path guest through the deepest mount covering it, and that mount in *hit: 0 or -ENAMETOOLONG. */
int64_t lx_mnt_map(const char *guest, char *out, size_t cap, lx_mnt_hit *hit);

/** @brief The mount that holds the file open on host descriptor h, in *hit: false when the table is off or no mount holds it. */
bool lx_mnt_fd_hit(int h, lx_mnt_hit *hit);

/** @brief statfs's f_flags for a mount: ST_VALID and the mount's ST_ flags (RDONLY, NOSUID, NODEV, NOEXEC, NOATIME, NODIRATIME, RELATIME), as the kernel's flags_by_mnt; relatime is the default unless the mount is noatime or strictatime, as mountinfo shows it. */
int64_t lx_mnt_st_flags(const lx_mnt_hit *hit);

/** @brief The guest path of host path host (the deepest backing that holds it), or false when no mount holds it. */
bool lx_mnt_guest_name(const char *host, char *out, size_t cap);

/** @brief The guest's working directory while the table is active (the guest path chdir gave), into out: false when none is kept. */
bool lx_mnt_cwd(char *out, size_t cap);

/** @brief Records the guest's working directory (an absolute normalized guest path). */
void lx_mnt_set_cwd(const char *guest);

/** @brief The mount the calling thread's last path lookup ended in. */
lx_mnt_hit lx_mnt_last(void);

/** @brief Records the mount a path lookup ended in, for lx_mnt_last. */
void lx_mnt_note(const lx_mnt_hit *hit);

/** @brief -EROFS when the last lookup ended in a read-only mount, else 0. */
int64_t lx_mnt_write_ok(void);

/** @brief Whether the last path resolved on this thread may run a program: -EACCES on a noexec mount (path_noexec), else 0. */
int64_t lx_mnt_exec_ok(void);

/** @brief Whether a device node at the last path resolved on this thread may be opened: -EACCES on a nodev mount (may_open), else 0. */
int64_t lx_mnt_dev_ok(void);

/** @brief The mount(2) operations on guest paths, after sys_mount.c's argument checks and privilege: 0 or the kernel's -errno. */
int64_t lx_mnt_bind(const char *src, const char *dst, bool rec, bool dst_dir, bool src_dir);
int64_t lx_mnt_new(const char *fstype, const char *source, const char *dst, uint32_t flags, const char *data, uint64_t *attached_id);
int64_t lx_mnt_remount(const char *dst, uint32_t flags, bool bind, const char *data);
/** @brief Captures a named tmpfs mount identity for reconfiguration. */
int64_t lx_mnt_pick_memory_fs(const char *path, uint64_t *id, uint64_t *table);
/** @brief Applies a superblock read-only change to the captured mount; requires lx_big. */
int64_t lx_mnt_reconfigure_memory_fs(uint64_t id, uint64_t table, int readonly);
/** @brief Captures a reference to a detached clone of a named tmpfs root. */
int64_t lx_mnt_clone_tree(const char *path, bool recursive, void *out);
int64_t lx_mnt_new_detached(bool ramfs, uint32_t mode, uint32_t flags, void *out);
int64_t lx_mnt_clone_map(const void *clone, const char *path, char *out, size_t cap, lx_mnt_hit *hit);
int64_t lx_mnt_map_from(uint64_t id, const char *path, char *out, size_t cap, lx_mnt_hit *hit);
size_t lx_mnt_clone_size(void);
/** @brief Attaches the captured tmpfs clone to the current guest namespace. */
int64_t lx_mnt_attach_clone(const void *clone, const char *dst, uint64_t *attached_id);
void lx_mnt_clone_set_attrs(void *clone, uint32_t set, uint32_t clear, bool recursive);
/** @brief Changes a detached clone's registry count without unmapping the local snapshot. */
void lx_mnt_clone_ref(const void *clone, bool acquire);
/** @brief Creates a detached mount descriptor for the supported open_tree clone form. */
int64_t lx_open_tree_clone(int32_t dirfd, uint64_t path, bool follow, bool cloexec, bool recursive, bool empty);
int64_t lx_detached_map(void *data, const char *path, char *out, size_t cap, lx_mnt_hit *hit);
int64_t lx_mnt_move(const char *src, const char *dst);
int64_t lx_mnt_set_basic_attrs(const char *path, uint32_t set, uint32_t clear);
int64_t lx_mnt_set_basic_attrs_by_id(uint64_t id, uint32_t set, uint32_t clear);
int64_t lx_mnt_propagation(const char *dst, uint32_t flags);
int64_t lx_mnt_umount(const char *dst, uint32_t flags);

/** @brief unshare and clone with CLONE_NEWNS: the process gets its own copy of the table (every mount with a new id, the file systems shared with the namespace it leaves), or renumbers the table in place when no other process shares it. */
int64_t lx_mnt_unshare(void *copy);

/** @brief Room for a copy of the table, taken before a fork so that its failure reaches the caller; lx_mnt_unshare uses it up. NULL when there is no memory. */
void *lx_mnt_copy_new(void);

/** @brief Gives back room from lx_mnt_copy_new in a process that does not use it. */
void lx_mnt_copy_free(void *copy);

/** @brief pivot_root(2) after the lookups and the privilege, in the kernel's order: EINVAL for a shared mount at put_old or above new_root or the root, a locked new_root, new_root not a mount point or put_old not at or under it; EBUSY when new_root or put_old is on the root's own mount. Then new_root is the root, the old root is mounted at put_old, and the working directory follows. */
int64_t lx_mnt_pivot(const char *new_root, const char *put_old);

/** @brief Turns the table on (the guest root and host views as its first mounts) before a mount operation or a mountinfo view: 0 or -ENOMEM. */
int64_t lx_mnt_activate(void);

/** @brief Resolves guest path guest through the table as host_path does, giving the resolved absolute guest path (symbolic links followed, the last only with follow) and its host path: 0 or -errno. */
int64_t lx_mnt_resolve(const char *guest, bool follow, char *resolved, char *host, size_t cap);

/** @brief The guest path of the directory guest descriptor fd is open on: 0, -EBADF or -ENOENT. */
int64_t lx_fd_guest_dir(int fd, char *out, size_t cap);

/** @brief One mount's metadata, copied under the table lock. */
typedef struct lx_mnt_view {
    uint64_t id, parent;
    uint32_t old, parent_old, flags, sb_flags, prop, peer;
    uint8_t kind;
    char point[1024], root[1024], backing[1024];
    char fstype[32], source[256], options[128];
} lx_mnt_view;

uint64_t lx_mnt_namespace_id(void);
int64_t lx_mnt_ns_open_locked(bool cloexec);
void lx_mnt_ns_ref(void *data, bool acquire);
bool lx_mnt_ns_restore(int fd, int backing);
bool lx_mnt_query_active(const void *data);
uint64_t lx_mnt_query_id(const void *data);
bool lx_mnt_query_inspect(void *data, uint64_t id, lx_mnt_view *view);
int64_t lx_mnt_query_list(void *data, uint64_t parent, uint64_t cursor, bool reverse, uint64_t *ids, size_t limit);
uint64_t lx_mnt_new_namespace_id(void);

/** @brief Copies the active guest table's mount ID into view, or returns false if not present. */
bool lx_mnt_inspect(uint64_t id, lx_mnt_view *view);
bool lx_mnt_clone_inspect(const void *clone, lx_mnt_view *view);
bool lx_detached_inspect(void *data, lx_mnt_view *view, bool *attached);

/** @brief Enumerates mount IDs in one guest subtree (parent=0 for the table), excluding the parent and the cursor. */
int64_t lx_mnt_list(uint64_t parent, uint64_t cursor, bool reverse, uint64_t *ids, size_t limit);

/** @brief Renders /proc/self/mountinfo (info) or /proc/self/mounts into buf: the length. */
size_t lx_mnt_render(char *buf, size_t cap, bool info);

#endif
