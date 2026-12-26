/**
 * @file sys_a_sys.c
 * @brief The calls that reach the kernel's own facilities, as xnu answers a process without entitlements: kdebug
 * (tracing is off, so the trace calls return 0 at once and kdebug_typefilter maps a fresh read-only, all-clear filter
 * page), thread_selfcounts (the thread's user time in mach ticks; instruction and cycle counts 0, as xnu leaves them
 * on hardware that has none), the entitlement-only oslog_coproc_reg, oslog_coproc and panic_with_data (EPERM),
 * swapon (ENOTSUP), settimeofday and adjtime (root only, then the host's clock), acct, reboot, nfssvc, getfh and
 * fhopen (root only), mount, unmount and funmount (the path, type and mount-point checks in xnu's order, then root
 * only), quotactl (no volume relift serves keeps quotas) and ptrace (a process can deny attachment, ask to be traced
 * and set the signal-exception flag; attaching to another process is refused as for a caller without the debugger
 * entitlement).
 */
#include "mhost.h"
#include "mhost_a.h"
#include "sys_a.h"

#include <stdio.h>
#include <string.h>

enum {
    E_PERM = 1,
    E_NOENT = 2,
    E_SRCH = 3,
    E_BADF = 9,
    E_FAULT = 14,
    E_INVAL = 22,
    E_NODEV = 19,
    E_NOTDIR = 20,
    E_NOTSUP = 45,
    E_NAMETOOLONG = 63,
    MFSNAMELEN = 15,
    TYPEFILTER_BYTES = 8192,
    PT_TRACE_ME = 0,
    PT_SIGEXC = 12,
    PT_FORCEQUOTA = 30,
    PT_DENY_ATTACH = 31,
};

static struct {
    bool traced;
    bool sigexc;
    bool noattach;
} T;

static bool is_root(void)
{
    mh_identity id;
    if (mh_ids(&id) != 0 && mh_cred_get(&id) != 0)
        return false;
    return id.euid == 0;
}

static int lookup(uint64_t at, char *host, size_t n, mh_file *st)
{
    char path[1024];
    if (!mac_get_str(path, at, sizeof path))
        return E_FAULT;
    const char *h = mac_host_path(path, host, n);
    if (h != host)
        snprintf(host, n, "%s", h);
    int64_t rc = mh_stat(MH_CWD, host, false, st);
    return rc < 0 ? (int)-rc : 0;
}

static bool mount_root(const char *host)
{
    char real[1024];
    mh_volume v;
    if (mh_realpath(host, real, sizeof real) != 0 || mh_volume_at(real, &v) != 0)
        return false;
    return strcmp(v.on, real) == 0;
}

static int do_mount(uint64_t type_at, uint64_t path_at, uint64_t data)
{
    char type[MFSNAMELEN + 1];
    size_t k = 0;
    for (; k < MFSNAMELEN; k++) {
        if (!mac_copyin(&type[k], type_at + k, 1))
            return E_FAULT;
        if (!type[k])
            break;
    }
    if (k == MFSNAMELEN)
        return E_NAMETOOLONG;
    char host[1024];
    mh_file st;
    int err = lookup(path_at, host, sizeof host, &st);
    if (err)
        return err;
    static const char *const known[] = { "apfs", "hfs", "nfs", "devfs", "nullfs", "lifs", "tmpfs", "autofs" };
    bool found = false;
    for (size_t i = 0; i < sizeof known / sizeof known[0]; i++)
        found |= strcmp(type, known[i]) == 0;
    if (!found)
        return E_NODEV;
    if ((st.mode & 0170000) != 0040000)
        return E_NOTDIR;
    bool with_args = strcmp(type, "apfs") == 0 || strcmp(type, "hfs") == 0 || strcmp(type, "nfs") == 0;
    if (with_args && !data)
        return E_FAULT;
    return E_PERM;
}

static int do_unmount(uint64_t path_at)
{
    char host[1024];
    mh_file st;
    int err = lookup(path_at, host, sizeof host, &st);
    if (err)
        return err;
    if (!mount_root(host))
        return E_INVAL;
    return E_PERM;
}

static int do_funmount(uint64_t fd)
{
    if (fd >= MAC_FDS || !mac.fds[fd].used)
        return E_BADF;
    mac_fd *f = &mac.fds[fd];
    if (f->dtype != MAC_DTYPE_VNODE || f->mem || f->host < 0)
        return E_NOTSUP;
    char real[1024];
    mh_volume v;
    if (mh_fd_path(f->host, real, sizeof real) != 0 || mh_volume_at(real, &v) != 0 || strcmp(v.on, real) != 0)
        return E_INVAL;
    return E_PERM;
}

static int do_quotactl(uint64_t path_at)
{
    char host[1024];
    mh_file st;
    int err = lookup(path_at, host, sizeof host, &st);
    return err ? err : E_NOTSUP;
}

static int do_typefilter(uint64_t addr_at, uint64_t size_at)
{
    if (!addr_at || !size_at)
        return E_INVAL;
    uint64_t size = (TYPEFILTER_BYTES + MAC_PAGE - 1) & ~(MAC_PAGE - 1);
    uint64_t at = mac_map_anon(0, size, 0, 1, 1);
    if (!at)
        return 12;
    if (!mac_copyout(addr_at, &at, 8)) {
        rl_vm_set(&mac.vm, at, size, 0, 0, RL_VM_DISCARD);
        return E_FAULT;
    }
    return 0;
}

static int do_selfcounts(uint32_t kind, uint64_t buf, uint64_t size)
{
    if (kind < 1 || kind > 6)
        return E_NOTSUP;
    int64_t cpu = mh_thread_cpu_ns();
    uint64_t ns = cpu > 0 ? (uint64_t)cpu : 0;
    uint64_t ticks = (uint64_t)((unsigned __int128)ns * mac_tick_hz() / 1000000000u);
    uint64_t rec[2][6];
    memset(rec, 0, sizeof rec);
    rec[0][2] = ticks;
    size_t one = kind <= 2 ? 16 : kind <= 4 ? 32 : 40;
    uint8_t out[2 * 40];
    memset(out, 0, sizeof out);
    unsigned levels = kind % 2 == 0 ? 2 : 1;
    for (unsigned i = 0; i < levels; i++)
        memcpy(out + i * one, rec[i], one);
    size_t n = one * levels;
    if (size < n)
        n = (size_t)size;
    return mac_copyout(buf, out, n) ? 0 : E_FAULT;
}

static int do_ptrace(uint32_t req, int32_t pid)
{
    switch (req) {
    case PT_DENY_ATTACH:
        T.noattach = true;
        return 0;
    case PT_FORCEQUOTA:
        return is_root() ? 0 : E_PERM;
    case PT_TRACE_ME:
        T.traced = true;
        return 0;
    case PT_SIGEXC:
        if (!T.traced)
            return E_INVAL;
        T.sigexc = true;
        return 0;
    default:
        if (pid < 2)
            return E_PERM;
        if (mh_getpgid((uint32_t)pid) < 0)
            return E_SRCH;
        return E_PERM;
    }
}

static int do_settime(uint64_t tv_at, uint64_t tz_at)
{
    if (!is_root())
        return E_PERM;
    int64_t tv[2] = { 0, 0 };
    if (tv_at && !mac_copyin(tv, tv_at, 16))
        return E_FAULT;
    uint8_t tz[8];
    if (tz_at && !mac_copyin(tz, tz_at, sizeof tz))
        return E_FAULT;
    if (!tv_at)
        return 0;
    int32_t usec = (int32_t)tv[1];
    if (tv[0] < 0 || usec < 0 || usec >= 1000000)
        return E_INVAL;
    int64_t rc = mh_settime(tv[0], usec);
    return rc < 0 ? (int)-rc : 0;
}

static int do_adjtime(uint64_t delta_at, uint64_t old_at)
{
    if (!is_root())
        return E_PERM;
    int64_t d[2];
    if (!mac_copyin(d, delta_at, 16))
        return E_FAULT;
    int64_t old = 0;
    int64_t rc = mh_adjtime(d[0] * 1000000 + (int32_t)d[1], &old);
    if (rc < 0)
        return (int)-rc;
    if (old_at) {
        int64_t o[2] = { old / 1000000, old % 1000000 };
        o[1] &= 0xffffffff;
        if (!mac_copyout(old_at, o, 16))
            return E_FAULT;
    }
    return 0;
}

int mac_sys_a_sys(rl_ctx *c, uint32_t nr, const uint64_t a[8], uint64_t r[2])
{
    (void)c;
    r[0] = 0;
    switch (nr) {
    case 26:
        return do_ptrace((uint32_t)a[0], (int32_t)a[1]);
    case 51:
        if (!is_root())
            return E_PERM;
        return a[0] ? E_NOTSUP : 0;
    case 55:
    case 155:
    case 161:
    case 248:
        return E_PERM;
    case 67:
    case 68:
    case 185:
        return E_PERM;
    case 85:
        return E_NOTSUP;
    case 122:
        return do_settime(a[0], a[1]);
    case 140:
        return do_adjtime(a[0], a[1]);
    case 159:
        return do_unmount(a[0]);
    case 164:
        return do_funmount((uint32_t)a[0]);
    case 165:
        return do_quotactl(a[0]);
    case 167:
        return do_mount(a[0], a[1], a[3]);
    case 177:
        return do_typefilter(a[0], a[1]);
    case 178:
    case 179:
    case 180:
        return 0;
    case 186:
        return do_selfcounts((uint32_t)a[0], a[1], a[2]);
    default:
        return E_INVAL;
    }
}
