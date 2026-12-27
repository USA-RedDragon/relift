/**
 * @file sys_priv.c
 * @brief The calls only a privileged process may make. The program runs as
 * the root of a user namespace with its own UTS namespace would: a guest
 * with CAP_SYS_ADMIN sets its own host and domain names (uname reports
 * them; the host's stay as they are), and the calls that need a capability
 * of the initial namespace (acct, reboot, syslog, vhangup, modules, kexec,
 * port I/O) return EPERM, checked in the kernel's order (kernel/sys.c,
 * kernel/reboot.c, kernel/printk, kernel/module, arch/x86/kernel/ioport.c).
 * Also the i386 olduname and oldolduname.
 */
#include "arch.h"
#include "compat.h"
#include "hostio.h"
#include "linux_priv.h"
#include "sys_proc.h"

#include <string.h>

enum { CAP_SYS_ADMIN = 21, UTS_LEN = 64, IO_BITMAP_BITS = 65536, OLD_UTS = 9 };

static lx_mutex g_uts_lock = LX_MUTEX_INIT;
static bool g_node_set, g_dom_set;
static char g_node[UTS_LEN + 1], g_dom[UTS_LEN + 1];

void lx_uts_names(char nodename[65], char domainname[65])
{
    lx_mutex_lock(&g_uts_lock);
    if (g_node_set)
        memcpy(nodename, g_node, sizeof g_node);
    else
        hio_nodename(nodename, 65);
    if (g_dom_set)
        memcpy(domainname, g_dom, sizeof g_dom);
    else
        strcpy(domainname, "(none)");
    lx_mutex_unlock(&g_uts_lock);
}

void lx_uts_fork_child(void) { g_uts_lock = (lx_mutex)LX_MUTEX_INIT; }

static int64_t set_name(uint64_t name, uint64_t len64, char *dst, bool *set)
{
    if (!lx_cred_capable(CAP_SYS_ADMIN))
        return -L_EPERM;
    int32_t len = (int32_t)len64;
    if (len < 0 || len > UTS_LEN)
        return -L_EINVAL;
    char tmp[UTS_LEN];
    if (len && !lx_get(tmp, name, (uint64_t)len))
        return -L_EFAULT;
    lx_mutex_lock(&g_uts_lock);
    memset(dst, 0, UTS_LEN + 1);
    memcpy(dst, tmp, (size_t)len);
    *set = true;
    lx_mutex_unlock(&g_uts_lock);
    return 0;
}

static int64_t sys_sethostname(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return set_name(a[0], a[1], g_node, &g_node_set);
}

static int64_t sys_setdomainname(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    return set_name(a[0], a[1], g_dom, &g_dom_set);
}

static int64_t sys_init_ns_only(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    (void)a;
    return -L_EPERM;
}

/** @brief Packed x86 descriptor, including the accessed bit set by Linux. */
static uint64_t ldt_entry(uint32_t base, uint32_t limit, uint32_t flags)
{
    uint32_t type = 1 | ((flags & 8) ? 0 : 2) | ((flags & 6) << 1);
    uint32_t high = (base & 0xff000000) | ((base >> 16) & 255) | (limit & 0xf0000);
    high |= (0x70 | type | ((flags & 32) ? 0 : 128)) << 8;
    high |= ((flags & 64) << 14) | ((flags & 1) << 22) | ((flags & 16) << 19);
    return ((uint64_t)high << 32) | (base << 16) | (limit & 0xffff);
}

int32_t lx_modify_ldt(uint32_t op, uint64_t addr, uint32_t count)
{
    if (op == 2) {
        const uint8_t empty[128] = {0};
        if (count > sizeof empty)
            count = sizeof empty;
        return !count || lx_put(addr, empty, count) ? (int32_t)count : -L_EFAULT;
    }
    if (op == 0) {
        lx_mutex_lock(&lx_big);
        if (!lx.ldt_present)
            count = 0;
        if (count > sizeof lx.ldt)
            count = sizeof lx.ldt;
        bool ok = !count || lx_put(addr, lx.ldt, count);
        lx_mutex_unlock(&lx_big);
        return ok ? (int32_t)count : -L_EFAULT;
    }
    if (op != 1 && op != 0x11)
        return -L_ENOSYS;
    uint32_t d[4];
    if (count != sizeof d)
        return -L_EINVAL;
    if (!lx_get(d, addr, sizeof d))
        return -L_EFAULT;
    uint32_t flags = d[3] & 127;
    if (d[0] >= 8192 || ((flags & 6) == 6 && (op == 1 || !(flags & 32))))
        return -L_EINVAL;
    bool clear = !d[1] && !d[2] && (op == 1 || flags == 0x28);
    if (op == 1)
        flags &= ~64u;
    lx_mutex_lock(&lx_big);
    lx.ldt[d[0]] = clear ? 0 : ldt_entry(d[1], d[2], flags);
    lx.ldt_present = true;
    lx_mutex_unlock(&lx_big);
    return 0;
}

static int64_t sys_iopl(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint32_t level = (uint32_t)a[0];
    if (level > 3)
        return -L_EINVAL;
    return level ? -L_EPERM : 0;
}

static int64_t sys_ioperm(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    uint64_t from = a[0], num = a[1];
    if (lx_arch_word == 4) {
        from = (uint32_t)from;
        num = (uint32_t)num;
    }
    if (from + num <= from || from + num > IO_BITMAP_BITS)
        return -L_EINVAL;
    return (int32_t)a[2] ? -L_EPERM : 0;
}

/** @brief No guest tracer can run in its target's thread group. Separate
 * runtime processes have no trace channel; never delegate to a host debugger.
 */
static int64_t sys_ptrace(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    enum { TRACE_ME = 0, ATTACH = 16, SEIZE = 0x4206, OPTIONS = 0x3000ff };
    if (a[0] == TRACE_ME)
        return -L_EPERM;
    int32_t tid = (int32_t)a[1];
    if (tid <= 0 || (a[0] != ATTACH && a[0] != SEIZE))
        return -L_ESRCH;
    bool local = tid == lx.pid;
    lx_mutex_lock(&lx_big);
    for (lx_thread *t = lx.threads; t && !local; t = t->next)
        local = t->tid == tid;
    lx_mutex_unlock(&lx_big);
    if (!local && hio_kill(tid, 0) == -L_ESRCH)
        return -L_ESRCH;
    if (a[0] == SEIZE && (a[2] || (a[3] & ~(uint64_t)OPTIONS)))
        return -L_EIO;
    return -L_EPERM;
}

lx_px_fn *lx_priv_call(uint32_t nr)
{
    if (nr == NR_iopl)
        return sys_iopl;
    if (nr == NR_ioperm)
        return sys_ioperm;
    /// coverage:region linux/syscalls-arm64
    switch (nr) {
    case NR_ptrace: return sys_ptrace;
    case NR_sethostname: return sys_sethostname;
    case NR_setdomainname: return sys_setdomainname;
    case NR_vhangup:
    case NR_acct:
    case NR_reboot:
    case NR_syslog:
    case NR_init_module:
    case NR_finit_module:
    case NR_delete_module:
    case NR_kexec_load: return sys_init_ns_only;
    default: return NULL;
    }
    /// coverage:end
}

static void put_field(uint8_t *dst, const char *src, size_t n)
{
    memset(dst, 0, n);
    size_t l = strlen(src);
    memcpy(dst, src, l < n - 1 ? l : n - 1);
}

int64_t lx_i386_olduname(uint64_t buf, bool oldold)
{
    if (!buf)
        return -L_EFAULT;
    l_utsname u;
    lx_uname_fill(&u);
    const char *f[5] = { u.sysname, u.nodename, u.release, u.version, u.machine };
    size_t n = oldold ? OLD_UTS : 65;
    uint8_t out[5 * 65];
    for (int i = 0; i < 5; i++)
        put_field(out + (size_t)i * n, f[i], n);
    return lx_put(buf, out, 5 * n) ? 0 : -L_EFAULT;
}
