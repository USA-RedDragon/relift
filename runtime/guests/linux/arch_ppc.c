/**
 * @file arch_ppc.c
 * @brief The Linux layer on 32-bit PowerPC: `sc` entry (number in r0,
 * arguments in r3 to r8, the result in r3 with CR0.SO set and r3 the
 * positive errno on failure), the PowerPC system call numbers mapped to the
 * layer's ids with the 32-bit layouts compat.h packs, the thread pointer in
 * r2, the 32-bit rt signal frame, a 32-bit initial stack and a 4 GiB guest
 * address space. Guest memory is big-endian: every structure goes through
 * the byte-order layer (gorder.h). Registers are reached through the
 * context of relift/ppc/abi.h.
 */
#include "abi_ppc.h"
#include "arch.h"
#include "sys_proc.h"
#include "sys_fs.h"
#include "sys_keys.h"
#include "compat.h"
#include "gorder.h"
#include "lxmisc.h"
#include "ppc.h"

#include <string.h>
#include <time.h>

const char lx_arch_name[] = "ppc";
const unsigned lx_arch_word = 4;
const bool lx_arch_big = true;
const char lx_arch_platform[] = "ppc";

/** @brief CR0.SO in the context's condition register bytes. */
#define CR0_SO 3

static const rl_guest_desc linux_guest = {
    .name = "linux",
    .page_size = L_PAGE,
    .address_bits = 32,
    .tick_hz = 1000000000,
};

int lx_arch_core_init(void) { return rl_core_init(&linux_guest, rl_ppc_cpu()); }

int lx_arch_vm_init(rl_vm *vm) { return rl_vm_init_size(vm, 1ull << 32, 0); }

/** @brief The trap hook of lifted code: `sc` is a system call; a trap instruction or an unknown estimate stops the program with a report. */
static int trap(rl_ctx *c, uint8_t *mem, uint32_t code, uint32_t insn)
{
    if (code == RL_PPC_TRAP_SC)
        return lx_syscall_entry(c, mem);
    return rl_guest_fatal(c, "trap", "trap 0x%x (word 0x%08x) at guest pc 0x%08llx is not a system call", code, insn,
                          (unsigned long long)c->pc);
}

void lx_arch_install_hooks(void)
{
    rl_ppc_set_safepoint_hook(lx_safepoint);
    rl_ppc_set_trap_hook(trap);
}

bool lx_arch_trampoline(void) { return rl_ppc_trampoline(); }
uint64_t rl_rtcode_enter(rl_ctx *c, uint8_t *mem) { return rl_dispatch_miss(c, mem); }

int lx_arch_call_guest(rl_ctx *c, uint8_t *mem, uint64_t entry) { return rl_call_guest(c, mem, entry); }

int lx_arch_start_guest(rl_ctx *c, uint8_t *mem, uint64_t entry) { return rl_call_guest(c, mem, entry); }

void lx_arch_sys_args(const rl_ctx *c, uint32_t *nr, uint64_t a[6])
{
    *nr = (uint32_t)c->r[0];
    for (int i = 0; i < 6; i++)
        a[i] = (uint32_t)c->r[3 + i];
}

void lx_arch_sys_result(rl_ctx *c, int64_t r)
{
    bool fail = r < 0 && r > -4096;
    c->r[3] = (uint32_t)(fail ? -r : r);
    c->cr[CR0_SO] = fail;
}

void lx_arch_sys_restart(rl_ctx *c, uint32_t nr, const uint64_t a[6])
{
    c->r[0] = nr;
    c->r[3] = a[0];
    c->cr[CR0_SO] = 0;
    rl_clrex(&c->excl);
}

void lx_arch_sys_begin(rl_ctx *c) { rl_clrex(&c->excl); }

bool lx_arch_traces_path(uint32_t nr) { return nr == PPC_open || nr == PPC_openat || nr == PPC_access || nr == PPC_stat64; }

uint64_t lx_arch_trap_bias(void) { return 0; }

uint64_t lx_arch_sp(const rl_ctx *c) { return c->r[1]; }

void lx_arch_set_sp(rl_ctx *c, uint64_t sp) { c->r[1] = (uint32_t)sp; }

uint64_t lx_arch_pc(const rl_ctx *c) { return c->pc; }

void lx_arch_set_pc(rl_ctx *c, uint64_t pc) { c->pc = (uint32_t)pc; }

uint64_t lx_arch_after_trap(const rl_ctx *c) { return c->pc; }

size_t lx_arch_aux_extra(const rl_linux_program *p, uint64_t (*out)[2])
{
    size_t n = 0;
    out[n][0] = L_AT_HWCAP;
    out[n++][1] = p->hwcap;
    out[n][0] = L_AT_HWCAP2;
    out[n++][1] = 0;
    out[n][0] = PPC_AT_DCACHEBSIZE;
    out[n++][1] = 32;
    out[n][0] = PPC_AT_ICACHEBSIZE;
    out[n++][1] = 32;
    out[n][0] = PPC_AT_UCACHEBSIZE;
    out[n++][1] = 0;
    return n;
}

int lx_arch_map_extra(void) { return 0; }

uint64_t lx_arch_space_top(const rl_vm *vm) { return vm->size; }

uint64_t lx_arch_frame_bytes(void) { return PPC_FRAME_BYTES + PPC_SIGNAL_FRAMESIZE + 16; }

uint64_t lx_arch_frame_place(uint64_t sp) { return (sp - PPC_FRAME_BYTES) & ~15ull; }

/** @brief Writes v as a guest word at p. */
static void put32(uint8_t *p, uint32_t v)
{
    v = lx_g32(v);
    memcpy(p, &v, 4);
}

/** @brief Writes v as a guest doubleword at p. */
static void put64(uint8_t *p, uint64_t v)
{
    v = lx_g64(v);
    memcpy(p, &v, 8);
}

static uint32_t get32(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return lx_g32(v);
}

static uint64_t get64(const uint8_t *p)
{
    uint64_t v;
    memcpy(&v, p, 8);
    return lx_g64(v);
}

int lx_arch_frame_build(rl_ctx *c, uint8_t *mem, uint64_t frame, int sig, const lx_pending_sig *p, const lx_sigaction *act, uint64_t resume)
{
    uint8_t *f = mem + frame;
    memset(f, 0, PPC_FRAME_BYTES);
    lx_pending_siginfo(p, sig, f + PPC_FRAME_INFO);
    uint8_t *uc = f + PPC_FRAME_UC;
    int32_t ss_flags = lx_cur()->on_altstack ? L_SS_ONSTACK : (lx_cur()->altstack_size ? 0 : L_SS_DISABLE);
    put32(uc + PPC_UC_STACK, (uint32_t)lx_cur()->altstack_sp);
    put32(uc + PPC_UC_STACK + 4, (uint32_t)ss_flags);
    put32(uc + PPC_UC_STACK + 8, (uint32_t)lx_cur()->altstack_size);
    uint64_t mc_addr = frame + PPC_FRAME_UC + PPC_UC_MCONTEXT;
    put32(uc + PPC_UC_REGS, (uint32_t)mc_addr);
    put32(uc + PPC_UC_SIGMASK, (uint32_t)lx_cur()->blocked);
    put32(uc + PPC_UC_SIGMASK + 4, (uint32_t)(lx_cur()->blocked >> 32));
    uint8_t *mc = uc + PPC_UC_MCONTEXT;
    for (int i = 0; i < 32; i++)
        put32(mc + PPC_MC_GREGS + 4 * i, (uint32_t)c->r[i]);
    put32(mc + 4 * PPC_PT_NIP, (uint32_t)resume);
    put32(mc + 4 * PPC_PT_MSR, 0xD032u);
    put32(mc + 4 * PPC_PT_ORIG_R3, (uint32_t)c->r[3]);
    put32(mc + 4 * PPC_PT_CTR, (uint32_t)c->ctr);
    put32(mc + 4 * PPC_PT_LNK, (uint32_t)c->lr);
    put32(mc + 4 * PPC_PT_XER, rl_ppc_xer(c));
    put32(mc + 4 * PPC_PT_CCR, rl_ppc_cr(c));
    for (int i = 0; i < 32; i++)
        put64(mc + PPC_MC_FREGS + 8 * i, c->f[i]);
    put64(mc + PPC_MC_FREGS + 8 * 32, c->fpscr);
    uint64_t sp = c->r[1];
    uint64_t newsp = frame - PPC_SIGNAL_FRAMESIZE;
    put32(mem + newsp, (uint32_t)sp);
    c->r[1] = newsp;
    c->r[3] = (uint32_t)sig;
    c->r[4] = (uint32_t)(frame + PPC_FRAME_INFO);
    c->r[5] = (uint32_t)(frame + PPC_FRAME_UC);
    c->r[6] = (uint32_t)frame;
    c->lr = (act->flags & L_SA_RESTORER) ? (uint32_t)act->restorer : 0;
    return 0;
}

uint64_t lx_arch_frame_restore(rl_ctx *c, uint8_t *mem, uint64_t frame, uint64_t *mask)
{
    const uint8_t *uc = mem + frame + PPC_FRAME_UC;
    const uint8_t *mc = uc + PPC_UC_MCONTEXT;
    for (int i = 0; i < 32; i++)
        c->r[i] = get32(mc + PPC_MC_GREGS + 4 * i);
    c->ctr = get32(mc + 4 * PPC_PT_CTR);
    c->lr = get32(mc + 4 * PPC_PT_LNK);
    rl_ppc_set_xer(c, get32(mc + 4 * PPC_PT_XER));
    rl_ppc_set_cr(c, get32(mc + 4 * PPC_PT_CCR));
    for (int i = 0; i < 32; i++)
        c->f[i] = get64(mc + PPC_MC_FREGS + 8 * i);
    c->fpscr = (uint32_t)get64(mc + PPC_MC_FREGS + 8 * 32);
    *mask = get32(uc + PPC_UC_SIGMASK) | (uint64_t)get32(uc + PPC_UC_SIGMASK + 4) << 32;
    return get32(mc + 4 * PPC_PT_NIP);
}

void lx_arch_redirect(rl_ctx *c, uint64_t resume_from) { c->pc = (uint32_t)resume_from; }

int lx_arch_clone_regs(rl_ctx *n, const rl_ctx *c, uint64_t flags, const uint64_t a[6])
{
    memcpy(n->r, c->r, sizeof n->r);
    memcpy(n->f, c->f, sizeof n->f);
    memcpy(n->ps1, c->ps1, sizeof n->ps1);
    memcpy(n->gqr, c->gqr, sizeof n->gqr);
    memcpy(n->cr, c->cr, sizeof n->cr);
    n->fpscr = c->fpscr;
    n->hid2 = c->hid2;
    n->lr = c->lr;
    n->ctr = c->ctr;
    n->so = c->so;
    n->ov = c->ov;
    n->ca = c->ca;
    n->xerbc = c->xerbc;
    if (flags & L_CLONE_SETTLS)
        n->r[2] = (uint32_t)a[3];
    n->r[3] = 0;
    n->cr[CR0_SO] = 0;
    if (a[1])
        n->r[1] = (uint32_t)a[1];
    n->pc = c->pc;
    return 0;
}

unsigned lx_arch_clone_ctid_arg(void) { return 4; }

int lx_arch_fork_regs(rl_ctx *c, uint64_t flags, const uint64_t a[6])
{
    if (flags & L_CLONE_SETTLS)
        c->r[2] = (uint32_t)a[3];
    if (a[1])
        c->r[1] = (uint32_t)a[1];
    return 0;
}

bool lx_arch_has_guarded_pages(const rl_linux_program *p)
{
    (void)p;
    return false;
}

void lx_arch_set_guarded(uint64_t addr, uint64_t size, bool on)
{
    (void)addr;
    (void)size;
    (void)on;
}

void lx_arch_copy_guarded(uint64_t dst, uint64_t src, uint64_t size)
{
    (void)dst;
    (void)src;
    (void)size;
}

void lx_arch_start_regs(rl_ctx *c, uint64_t sp, uint64_t entry)
{
    memset(c->r, 0, sizeof c->r);
    c->r[1] = (uint32_t)sp;
    c->lr = 0;
    c->ctr = 0;
    memset(c->cr, 0, sizeof c->cr);
    c->pc = (uint32_t)entry;
}

const struct rl_gdb_cpu *lx_arch_gdb(void) { return NULL; }

static uint32_t open_flags(uint32_t f)
{
    uint32_t o = f & ~(uint32_t)(PPC_O_DIRECT | PPC_O_LARGEFILE | PPC_O_DIRECTORY | PPC_O_NOFOLLOW);
    if (f & PPC_O_DIRECT)
        o |= L_O_DIRECT;
    if (f & PPC_O_LARGEFILE)
        o |= L_O_LARGEFILE;
    if (f & PPC_O_DIRECTORY)
        o |= L_O_DIRECTORY;
    if (f & PPC_O_NOFOLLOW)
        o |= L_O_NOFOLLOW;
    return o;
}

/** @brief Reject direct I/O rather than silently opening a buffered file. */
static uint32_t openat2_flags(uint32_t flags) { return flags & PPC_O_DIRECT ? UINT32_MAX : open_flags(flags); }

static int64_t openat2_ppc(rl_ctx *c, uint8_t *mem, const uint64_t a[6]) { return lx_openat2(c, mem, a, openat2_flags); }

static uint32_t open_flags_back(uint32_t f)
{
    uint32_t o = f & ~(uint32_t)(L_O_DIRECT | L_O_LARGEFILE | L_O_DIRECTORY | L_O_NOFOLLOW);
    if (f & L_O_DIRECT)
        o |= PPC_O_DIRECT;
    if (f & L_O_LARGEFILE)
        o |= PPC_O_LARGEFILE;
    if (f & L_O_DIRECTORY)
        o |= PPC_O_DIRECTORY;
    if (f & L_O_NOFOLLOW)
        o |= PPC_O_NOFOLLOW;
    return o;
}

/** @brief The mmap flags in the layer's (generic) values. */
static uint64_t map_flags(uint64_t f)
{
    uint64_t o = f & ~(uint64_t)(PPC_MAP_NORESERVE | PPC_MAP_LOCKED);
    if (f & PPC_MAP_NORESERVE)
        o |= L_MAP_NORESERVE;
    if (f & PPC_MAP_LOCKED)
        o |= L_MAP_LOCKED_GENERIC;
    return o;
}

/** @brief The generic ioctl request of a PowerPC one. */
static uint64_t ioctl_request(uint64_t req)
{
    switch ((uint32_t)req) {
    case PPC_TIOCGWINSZ: return L_TIOCGWINSZ;
    case PPC_FIONREAD: return L_FIONREAD;
    case PPC_FIONBIO: return L_FIONBIO;
    default: return req;
    }
}

static uint64_t sx(uint64_t v) { return (uint64_t)(int64_t)(int32_t)v; }

/** @brief A 64-bit argument passed in a register pair, high word first, starting at an odd register (r5 and r6 for the third argument pair). */
static uint64_t pair(uint64_t hi, uint64_t lo) { return (hi << 32) | (lo & 0xffffffffu); }

static int64_t ppc_stat(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    l_stat st;
    int64_t rc = a[2] == PPC_fstat ? lx_stat_fd((int)a[0], &st) :
        lx_stat_at(L_AT_FDCWD, a[0], a[2] == PPC_lstat ? L_AT_SYMLINK_NOFOLLOW : 0, &st);
    if (rc < 0)
        return rc;
    if (st.st_ino > UINT32_MAX || st.st_nlink > UINT16_MAX || (uint64_t)st.st_size > INT32_MAX)
        return -L_EOVERFLOW;
    uint32_t w[18] = {
        (uint32_t)st.st_dev, (uint32_t)st.st_ino, st.st_mode, 0, st.st_uid, st.st_gid,
        (uint32_t)st.st_rdev, (uint32_t)st.st_size, (uint32_t)st.st_blksize, (uint32_t)st.st_blocks,
        (uint32_t)st.st_atime_sec, (uint32_t)st.st_atime_ns, (uint32_t)st.st_mtime_sec, (uint32_t)st.st_mtime_ns,
        (uint32_t)st.st_ctime_sec, (uint32_t)st.st_ctime_ns, 0, 0,
    };
    uint16_t links = (uint16_t)st.st_nlink;
    memcpy((uint8_t *)w + 12, &links, sizeof links);
    return lx_put_as(a[1], w, "3w2h14w") ? 0 : -L_EFAULT;
}

/// coverage: linux/syscalls-ppc32 1 3 4 5 6 8 9 14 16 18 20 28 36 42 54 55 82 83 84 89 91 92 93 95
/// coverage: linux/syscalls-ppc32 104 105 125 133 140 141 142 144 148 150 151 152 153 172 181 186 191 192 193 194 197 204 205 206
/// coverage: linux/syscalls-ppc32 209 210 211 212 213 214 215 216 217 218 219 220 226 227 228 229 230 231 233 236 237 239 254
/// coverage: linux/syscalls-ppc32 273 274 275 276 277 280 283 284 285 286 287 288 289 307 308 309 317 320 321 348 357 365
/// coverage: linux/syscalls-ppc32 378 379 380 381 388 413 416 437 439 441 463 464 465 466
/// coverage: linux/syscalls-ppc32 106 107 108 355 356
int64_t lx_arch_syscall(rl_ctx *c, uint8_t *mem, uint32_t nr, const uint64_t a[6])
{
    uint64_t b[6];
    memcpy(b, a, sizeof b);
    uint32_t id = NR_unmapped | nr;
    const uint64_t cwd = (uint64_t)(int64_t)L_AT_FDCWD;
    switch (nr) {
    case PPC_exit: id = NR_exit; break;
    case PPC_exit_group: id = NR_exit_group; break;
    case PPC_read: id = NR_read; break;
    case PPC_write: id = NR_write; break;
    case PPC_close: id = NR_close; break;
    case PPC_open:
        id = NR_openat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = open_flags((uint32_t)a[1]);
        b[3] = a[2];
        break;
    case PPC_openat:
        id = NR_openat;
        b[0] = sx(a[0]);
        b[2] = open_flags((uint32_t)a[2]);
        break;
    case PPC_lseek: {
        b[1] = sx(a[1]);
        int64_t r = lx_dispatch(c, mem, NR_lseek, b);
        return r > INT32_MAX ? -L_EOVERFLOW : r;
    }
    case PPC_llseek: {
        b[1] = pair(a[1], a[2]);
        b[2] = a[4];
        int64_t r = lx_dispatch(c, mem, NR_lseek, b);
        if (r < 0)
            return r;
        return lx_put_u64(a[3], (uint64_t)r) ? 0 : -L_EFAULT;
    }
    case PPC_pread64:
    case PPC_pwrite64:
        id = nr == PPC_pread64 ? NR_pread64 : NR_pwrite64;
        b[3] = pair(a[4], a[5]);
        break;
    case PPC_truncate:
    case PPC_ftruncate:
        id = nr == PPC_truncate ? NR_truncate : NR_ftruncate;
        b[1] = sx(a[1]);
        break;
    case PPC_truncate64:
    case PPC_ftruncate64:
        id = nr == PPC_truncate64 ? NR_truncate : NR_ftruncate;
        b[1] = pair(a[2], a[3]);
        break;
    case PPC_readv: id = NR_readv; break;
    case PPC_writev: id = NR_writev; break;
    case PPC_preadv:
    case PPC_pwritev:
    case PPC_preadv2:
    case PPC_pwritev2:
        id = nr == PPC_preadv ? NR_preadv : nr == PPC_pwritev ? NR_pwritev : nr == PPC_preadv2 ? NR_preadv2 : NR_pwritev2;
        b[3] = pair(a[4], a[3]);
        b[4] = nr == PPC_preadv2 || nr == PPC_pwritev2 ? a[5] : 0;
        break;
    case PPC_oldstat: return lx_io_call(lx_fs_oldstat, c, mem, a);
    case PPC_oldlstat: return lx_io_call(lx_fs_oldlstat, c, mem, a);
    case PPC_oldfstat: return lx_io_call(lx_fs_oldfstat, c, mem, a);
    case PPC_stat:
    case PPC_lstat:
    case PPC_fstat:
        b[2] = nr;
        return lx_io_call(ppc_stat, c, mem, b);
    case PPC_stat64:
    case PPC_lstat64:
        id = NR_newfstatat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = a[1];
        b[3] = nr == PPC_lstat64 ? L_AT_SYMLINK_NOFOLLOW : 0;
        break;
    case PPC_fstat64: id = NR_fstat; break;
    case PPC_fstatat64:
        id = NR_newfstatat;
        b[0] = sx(a[0]);
        break;
    case PPC_statx:
        id = NR_statx;
        b[0] = sx(a[0]);
        break;
    case PPC_access:
        id = NR_faccessat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = a[1];
        b[3] = 0;
        break;
    case PPC_faccessat:
        id = NR_faccessat;
        b[0] = sx(a[0]);
        b[3] = 0;
        break;
    case PPC_openat2: return lx_io_call(openat2_ppc, c, mem, a);
    case PPC_faccessat2:
        id = NR_faccessat2;
        b[0] = sx(a[0]);
        break;
    case PPC_creat:
        id = NR_openat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = L_O_CREAT | L_O_WRONLY | L_O_TRUNC;
        b[3] = a[1];
        break;
    case PPC_fchdir: id = NR_fchdir; break;
    case PPC_setxattr: id = NR_setxattr; break;
    case PPC_lsetxattr: id = NR_lsetxattr; break;
    case PPC_fsetxattr: id = NR_fsetxattr; break;
    case PPC_getxattr: id = NR_getxattr; break;
    case PPC_lgetxattr: id = NR_lgetxattr; break;
    case PPC_fgetxattr: id = NR_fgetxattr; break;
    case PPC_listxattr: id = NR_listxattr; break;
    case PPC_llistxattr: id = NR_llistxattr; break;
    case PPC_flistxattr: id = NR_flistxattr; break;
    case PPC_removexattr: id = NR_removexattr; break;
    case PPC_lremovexattr: id = NR_lremovexattr; break;
    case PPC_fremovexattr: id = NR_fremovexattr; break;
    case PPC_statfs: return lx_io_call(lx_fs_statfs32, c, mem, a);
    case PPC_fstatfs: return lx_io_call(lx_fs_fstatfs32, c, mem, a);
    case PPC_statfs64: return lx_io_call(lx_fs_statfs64_aligned, c, mem, a);
    case PPC_fstatfs64: return lx_io_call(lx_fs_fstatfs64_aligned, c, mem, a);
    case PPC_umount2: id = NR_umount2; break;
    case PPC_mount: id = NR_mount; break;
    case PPC_open_tree: id = NR_open_tree; break;
    case PPC_open_tree_attr: id = NR_open_tree_attr; break;
    case PPC_move_mount: id = NR_move_mount; break;
    case PPC_mount_setattr: id = NR_mount_setattr; break;
    case PPC_statmount: id = NR_statmount; break;
    case PPC_listmount: id = NR_listmount; break;
    case PPC_lsm_get_self_attr: id = NR_lsm_get_self_attr; break;
    case PPC_lsm_set_self_attr: id = NR_lsm_set_self_attr; break;
    case PPC_lsm_list_modules: id = NR_lsm_list_modules; break;
    case PPC_setxattrat: id = NR_setxattrat; break;
    case PPC_getxattrat: id = NR_getxattrat; break;
    case PPC_listxattrat: id = NR_listxattrat; break;
    case PPC_removexattrat: id = NR_removexattrat; break;
    case PPC_file_getattr: id = NR_file_getattr; break;
    case PPC_file_setattr: id = NR_file_setattr; break;
    case PPC_fsopen: id = NR_fsopen; break;
    case PPC_fsconfig: id = NR_fsconfig; break;
    case PPC_fsmount: id = NR_fsmount; break;
    case PPC_fspick: id = NR_fspick; break;
    case PPC_mkdir:
        id = NR_mkdirat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = a[1];
        break;
    case PPC_mkdirat:
        id = NR_mkdirat;
        b[0] = sx(a[0]);
        break;
    case PPC_mknod:
        id = NR_mknodat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = a[1];
        b[3] = a[2];
        break;
    case PPC_mknodat:
        id = NR_mknodat;
        b[0] = sx(a[0]);
        break;
    case PPC_unlink:
    case PPC_rmdir:
        id = NR_unlinkat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = nr == PPC_rmdir ? L_AT_REMOVEDIR : 0;
        break;
    case PPC_unlinkat:
        id = NR_unlinkat;
        b[0] = sx(a[0]);
        break;
    case PPC_rename:
        id = NR_renameat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = cwd;
        b[3] = a[1];
        break;
    case PPC_renameat:
        id = NR_renameat;
        b[0] = sx(a[0]);
        b[2] = sx(a[2]);
        break;
    case PPC_renameat2:
        id = NR_renameat2;
        b[0] = sx(a[0]);
        b[2] = sx(a[2]);
        break;
    case PPC_link:
        id = NR_linkat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = cwd;
        b[3] = a[1];
        b[4] = 0;
        break;
    case PPC_linkat:
        id = NR_linkat;
        b[0] = sx(a[0]);
        b[2] = sx(a[2]);
        break;
    case PPC_symlink:
        id = NR_symlinkat;
        b[1] = cwd;
        b[2] = a[1];
        break;
    case PPC_symlinkat:
        id = NR_symlinkat;
        b[1] = sx(a[1]);
        break;
    case PPC_readlink:
        id = NR_readlinkat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = a[1];
        b[3] = a[2];
        break;
    case PPC_readlinkat:
        id = NR_readlinkat;
        b[0] = sx(a[0]);
        break;
    case PPC_chmod:
        id = NR_fchmodat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = a[1];
        b[3] = 0;
        break;
    case PPC_fchmod: id = NR_fchmod; break;
    case PPC_chown:
    case PPC_lchown:
        id = NR_fchownat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = a[1];
        b[3] = a[2];
        b[4] = nr == PPC_lchown ? L_AT_SYMLINK_NOFOLLOW : 0;
        break;
    case PPC_fchown: id = NR_fchown; break;
    case PPC_fchownat:
        id = NR_fchownat;
        b[0] = sx(a[0]);
        break;
    case PPC_fchmodat:
        id = NR_fchmodat;
        b[0] = sx(a[0]);
        b[3] = 0;
        break;
    case PPC_fchmodat2:
        id = NR_fchmodat2;
        b[0] = sx(a[0]);
        break;
    case PPC_chdir: id = NR_chdir; break;
    case PPC_getcwd: id = NR_getcwd; break;
    case PPC_dup: id = NR_dup; break;
    case PPC_dup2:
        if (a[0] == a[1])
            return lx_dispatch(c, mem, NR_fcntl, (uint64_t[6]){ a[0], L_F_GETFD, 0, 0, 0, 0 }) < 0 ? -L_EBADF : (int64_t)a[1];
        id = NR_dup3;
        b[2] = 0;
        break;
    case PPC_dup3: id = NR_dup3; break;
    case PPC_pipe:
        id = NR_pipe2;
        b[1] = 0;
        break;
    case PPC_pipe2: id = NR_pipe2; break;
    case PPC_ioctl:
        id = NR_ioctl;
        b[1] = ioctl_request(a[1]);
        break;
    case PPC_umask: id = NR_umask; break;
    case PPC_fsync: id = NR_fsync; break;
    case PPC_fdatasync: id = NR_fdatasync; break;
    case PPC_sync: id = NR_sync; break;
    case PPC_syncfs: id = NR_syncfs; break;
    case PPC_name_to_handle_at: id = NR_name_to_handle_at; break;
    case PPC_open_by_handle_at:
        id = NR_open_by_handle_at;
        b[2] = open_flags((uint32_t)a[2]);
        break;
    case PPC_flock: id = NR_flock; break;
    case PPC_readdir: return lx_fs_readdir(c, mem, a);
    case PPC_getdents: return lx_fs_getdents(c, mem, a);
    case PPC_getdents64: id = NR_getdents64; break;
    case PPC_fcntl:
    case PPC_fcntl64: {
        id = NR_fcntl;
        if (a[1] == L_F_SETFL)
            b[2] = open_flags((uint32_t)a[2]);
        int64_t r = lx_dispatch(c, mem, id, b);
        return a[1] == L_F_GETFL && r >= 0 ? (int64_t)open_flags_back((uint32_t)r) : r;
    }
    case PPC_select: return lx_io_call(lx_fs_old_select, c, mem, a);
    case PPC_newselect: return lx_io_call(lx_fs_select, c, mem, a);
    case PPC_poll: id = NR_poll_ms; break;
    case PPC_ppoll:
        lx_ts32 = true;
        id = NR_ppoll;
        break;
    case PPC_ppoll_time64: id = NR_ppoll; break;
    case PPC_pselect6:
        lx_ts32 = true;
        id = NR_pselect6;
        break;
    case PPC_pselect6_time64: id = NR_pselect6; break;
    case PPC_brk: id = NR_brk; break;
    case PPC_munmap: id = NR_munmap; break;
    case PPC_mprotect: id = NR_mprotect; break;
    case PPC_mremap: id = NR_mremap; break;
    case PPC_remap_file_pages: id = NR_remap_file_pages; break;
    case PPC_msync: id = NR_msync; break;
    case PPC_mincore: id = NR_mincore; break;
    case PPC_membarrier: id = NR_membarrier; break;
    case PPC_cachestat: id = NR_cachestat; break;
    case PPC_madvise: id = NR_madvise; break;
    case PPC_mbind: id = NR_mbind; break;
    case PPC_get_mempolicy: id = NR_get_mempolicy; break;
    case PPC_set_mempolicy: id = NR_set_mempolicy; break;
    case PPC_migrate_pages: id = NR_migrate_pages; break;
    case PPC_move_pages: id = NR_move_pages; break;
    case PPC_set_mempolicy_home_node: id = NR_set_mempolicy_home_node; break;
    case PPC_mlock: id = NR_mlock; break;
    case PPC_munlock: id = NR_munlock; break;
    case PPC_mlockall:
        if (a[0] & ~UINT64_C(0xe000))
            return -L_EINVAL;
        id = NR_mlockall;
        b[0] = a[0] >> 13;
        break;
    case PPC_munlockall: id = NR_munlockall; break;
    case PPC_mlock2: id = NR_mlock2; break;
    case PPC_mmap:
        id = NR_mmap;
        b[3] = map_flags(a[3]);
        break;
    case PPC_mmap2:
        id = NR_mmap;
        b[3] = map_flags(a[3]);
        b[5] = a[5] << 12;
        break;
    case PPC_clone: id = NR_clone; break;
    case PPC_fork:
        id = NR_clone;
        b[0] = L_SIGCHLD;
        b[1] = 0;
        break;
    case PPC_vfork:
        id = NR_clone;
        b[0] = L_CLONE_VM | L_CLONE_VFORK | L_SIGCHLD;
        b[1] = 0;
        break;
    case PPC_execve: id = NR_execve; break;
    case PPC_pause:
        id = NR_ppoll;
        b[0] = b[1] = b[2] = b[3] = 0;
        b[4] = 8;
        break;
    case PPC_waitpid:
        id = NR_wait4;
        b[3] = 0;
        break;
    case PPC_wait4: id = NR_wait4; break;
    case PPC_socket: id = NR_socket; break;
    case PPC_socketpair: id = NR_socketpair; break;
    case PPC_bind: id = NR_bind; break;
    case PPC_connect: id = NR_connect; break;
    case PPC_listen: id = NR_listen; break;
    case PPC_accept: id = NR_accept; break;
    case PPC_accept4: id = NR_accept4; break;
    case PPC_getsockopt: id = NR_getsockopt; break;
    case PPC_setsockopt: id = NR_setsockopt; break;
    case PPC_getsockname: id = NR_getsockname; break;
    case PPC_getpeername: id = NR_getpeername; break;
    case PPC_sendto: id = NR_sendto; break;
    case PPC_sendmsg: id = NR_sendmsg; break;
    case PPC_recvfrom: id = NR_recvfrom; break;
    case PPC_recvmsg: id = NR_recvmsg; break;
    case PPC_shutdown: id = NR_shutdown; break;
    case PPC_sendfile: return lx_io_call(lx_fs_sendfile32, c, mem, a);
    case PPC_sendfile64: id = NR_sendfile; break;
    case PPC_copy_file_range: id = NR_copy_file_range; break;
    case PPC_splice: id = NR_splice; break;
    case PPC_tee: id = NR_tee; break;
    case PPC_vmsplice: id = NR_vmsplice; break;
    case PPC_readahead:
        id = NR_readahead;
        b[1] = pair(a[2], a[3]);
        b[2] = a[4];
        break;
    case PPC_fadvise64:
        id = NR_fadvise64;
        b[1] = pair(a[2], a[3]);
        b[2] = a[4];
        b[3] = a[5];
        break;
    case PPC_fadvise64_64:
        id = NR_fadvise64;
        b[1] = pair(a[2], a[3]);
        b[2] = pair(a[4], a[5]);
        b[3] = a[1];
        break;
    case PPC_sync_file_range2:
        id = NR_sync_file_range;
        b[1] = pair(a[2], a[3]);
        b[2] = pair(a[4], a[5]);
        b[3] = a[1];
        break;
    case PPC_fallocate:
        id = NR_fallocate;
        b[2] = pair(a[2], a[3]);
        b[3] = pair(a[4], a[5]);
        break;
    case PPC_io_setup: id = NR_io_setup; break;
    case PPC_io_destroy: id = NR_io_destroy; break;
    case PPC_io_getevents:
        lx_ts32 = true;
        id = NR_io_getevents;
        break;
    case PPC_io_submit: id = NR_io_submit; break;
    case PPC_io_cancel: id = NR_io_cancel; break;
    case PPC_io_pgetevents:
        lx_ts32 = true;
        id = NR_io_pgetevents;
        break;
    case PPC_io_pgetevents_time64: id = NR_io_pgetevents; break;
    case PPC_ioprio_set: id = NR_ioprio_set; break;
    case PPC_ioprio_get: id = NR_ioprio_get; break;
    case PPC_clone3: id = NR_clone3; break;
    case PPC_close_range: id = NR_close_range; break;
    case PPC_memfd_create: id = NR_memfd_create; break;
    case PPC_rseq: id = NR_rseq; break;
    case PPC_sigreturn:
    case PPC_rt_sigreturn: id = NR_rt_sigreturn; break;
    case PPC_rt_sigaction: id = NR_rt_sigaction; break;
    case PPC_rt_sigprocmask: id = NR_rt_sigprocmask; break;
    case PPC_rt_sigpending: id = NR_rt_sigpending; break;
    case PPC_rt_sigqueueinfo: id = NR_rt_sigqueueinfo; break;
    case PPC_rt_tgsigqueueinfo: id = NR_rt_tgsigqueueinfo; break;
    case PPC_rt_sigsuspend: id = NR_rt_sigsuspend; break;
    case PPC_rt_sigtimedwait:
        lx_ts32 = true;
        id = NR_rt_sigtimedwait;
        break;
    case PPC_rt_sigtimedwait_time64: id = NR_rt_sigtimedwait; break;
    case PPC_sigaltstack: id = NR_sigaltstack; break;
    case PPC_kill: id = NR_kill; break;
    case PPC_tkill: id = NR_tkill; break;
    case PPC_tgkill: id = NR_tgkill; break;
    case PPC_mq_open: id = NR_mq_open; break;
    case PPC_mq_unlink: id = NR_mq_unlink; break;
    case PPC_mq_timedsend:
        lx_ts32 = true;
        id = NR_mq_timedsend;
        break;
    case PPC_mq_timedreceive:
        lx_ts32 = true;
        id = NR_mq_timedreceive;
        break;
    case PPC_mq_timedsend_time64: id = NR_mq_timedsend; break;
    case PPC_mq_timedreceive_time64: id = NR_mq_timedreceive; break;
    case PPC_mq_notify: id = NR_mq_notify; break;
    case PPC_mq_getsetattr: id = NR_mq_getsetattr; break;
    case PPC_add_key: id = NR_add_key; break;
    case PPC_request_key: id = NR_request_key; break;
    case PPC_keyctl: id = NR_keyctl; break;
    case PPC_semget: id = NR_semget; break;
    case PPC_semctl: id = NR_semctl; break;
    case PPC_shmget: id = NR_shmget; break;
    case PPC_shmctl: id = NR_shmctl; break;
    case PPC_shmat: id = NR_shmat; break;
    case PPC_shmdt: id = NR_shmdt; break;
    case PPC_msgget: id = NR_msgget; break;
    case PPC_msgsnd: id = NR_msgsnd; break;
    case PPC_msgrcv: id = NR_msgrcv; break;
    case PPC_msgctl: id = NR_msgctl; break;
    case PPC_getpid: id = NR_getpid; break;
    case PPC_getppid: id = NR_getppid; break;
    case PPC_gettid: id = NR_gettid; break;
    case PPC_setuid: id = NR_setuid; break;
    case PPC_setgid: id = NR_setgid; break;
    case PPC_setreuid: id = NR_setreuid; break;
    case PPC_setregid: id = NR_setregid; break;
    case PPC_setresuid: id = NR_setresuid; break;
    case PPC_setresgid: id = NR_setresgid; break;
    case PPC_getuid: id = NR_getuid; break;
    case PPC_geteuid: id = NR_geteuid; break;
    case PPC_getgid: id = NR_getgid; break;
    case PPC_getegid: id = NR_getegid; break;
    case PPC_getresuid: id = NR_getresuid; break;
    case PPC_getresgid: id = NR_getresgid; break;
    case PPC_setgroups: id = NR_setgroups; break;
    case PPC_setfsuid: id = NR_setfsuid; break;
    case PPC_setfsgid: id = NR_setfsgid; break;
    case PPC_capget: id = NR_capget; break;
    case PPC_capset: id = NR_capset; break;
    case PPC_getgroups: id = NR_getgroups; break;
    case PPC_setpgid: id = NR_setpgid; break;
    case PPC_getpgid: id = NR_getpgid; break;
    case PPC_getpgrp: b[0] = 0; id = NR_getpgid; break;
    case PPC_setsid: id = NR_setsid; break;
    case PPC_getsid: id = NR_getsid; break;
    case PPC_getpriority: id = NR_getpriority; break;
    case PPC_setpriority: id = NR_setpriority; break;
    case PPC_uname: id = NR_uname; break;
    case PPC_sysinfo: id = NR_sysinfo; break;
    case PPC_times: id = NR_times; break;
    case PPC_getrusage: id = NR_getrusage; break;
    case PPC_getrandom: id = NR_getrandom; break;
    case PPC_prctl: id = NR_prctl; break;
    case PPC_sched_setparam: id = NR_sched_setparam; break;
    case PPC_sched_getparam: id = NR_sched_getparam; break;
    case PPC_sched_setscheduler: id = NR_sched_setscheduler; break;
    case PPC_sched_rr_get_interval:
        lx_ts32 = true;
        id = NR_sched_rr_get_interval;
        break;
    case PPC_sched_rr_get_interval_time64: id = NR_sched_rr_get_interval; break;
    case PPC_sched_yield: id = NR_sched_yield; break;
    case PPC_sched_setattr: id = NR_sched_setattr; break;
    case PPC_sched_getattr: id = NR_sched_getattr; break;
    case PPC_sched_getscheduler: id = NR_sched_getscheduler; break;
    case PPC_sched_get_priority_max: id = NR_sched_get_priority_max; break;
    case PPC_sched_get_priority_min: id = NR_sched_get_priority_min; break;
    case PPC_sched_getaffinity: id = NR_sched_getaffinity; break;
    case PPC_sched_setaffinity: id = NR_sched_setaffinity; break;
    case PPC_set_tid_address: id = NR_set_tid_address; break;
    case PPC_set_robust_list: id = NR_set_robust_list; break;
    case PPC_get_robust_list: id = NR_get_robust_list; break;
    case PPC_getrlimit:
    case PPC_ugetrlimit:
        lx_rlim32 = true;
        id = NR_getrlimit;
        break;
    case PPC_setrlimit:
        lx_rlim32 = true;
        id = NR_setrlimit;
        break;
    case PPC_prlimit64: id = NR_prlimit64; break;
    case PPC_getitimer: id = NR_getitimer; break;
    case PPC_setitimer: id = NR_setitimer; break;
    case PPC_gettimeofday: id = NR_gettimeofday; break;
    case PPC_adjtimex:
        lx_ts32 = true;
        id = NR_adjtimex;
        break;
    case PPC_clock_adjtime:
        lx_ts32 = true;
        id = NR_clock_adjtime;
        break;
    case PPC_clock_adjtime64: id = NR_clock_adjtime; break;
    case PPC_time: {
        int64_t t = (int64_t)time(NULL);
        if (a[0] && !lx_put_u32(a[0], (uint32_t)t))
            return -L_EFAULT;
        return (int32_t)t;
    }
    case PPC_timer_create: id = NR_timer_create; break;
    case PPC_timer_settime:
        lx_ts32 = true;
        id = NR_timer_settime;
        break;
    case PPC_timer_gettime:
        lx_ts32 = true;
        id = NR_timer_gettime;
        break;
    case PPC_timer_getoverrun: id = NR_timer_getoverrun; break;
    case PPC_timer_delete: id = NR_timer_delete; break;
    case PPC_timer_gettime64: id = NR_timer_gettime; break;
    case PPC_timer_settime64: id = NR_timer_settime; break;
    case PPC_clock_gettime:
        lx_ts32 = true;
        id = NR_clock_gettime;
        break;
    case PPC_clock_gettime64: id = NR_clock_gettime; break;
    case PPC_clock_getres:
        lx_ts32 = true;
        id = NR_clock_getres;
        break;
    case PPC_clock_getres_time64: id = NR_clock_getres; break;
    case PPC_nanosleep:
        lx_ts32 = true;
        id = NR_nanosleep;
        break;
    case PPC_clock_nanosleep:
        lx_ts32 = true;
        id = NR_clock_nanosleep;
        break;
    case PPC_clock_nanosleep_time64: id = NR_clock_nanosleep; break;
    case PPC_futex:
        lx_ts32 = true;
        id = NR_futex;
        break;
    case PPC_futex_time64: id = NR_futex; break;
    case PPC_futex_waitv: id = NR_futex_waitv; break;
    case PPC_futex_wake: id = NR_futex_wake; break;
    case PPC_futex_wait: id = NR_futex_wait; break;
    case PPC_futex_requeue: id = NR_futex_requeue; break;
    case PPC_utimensat:
        lx_ts32 = true;
        id = NR_utimensat;
        b[0] = sx(a[0]);
        break;
    case PPC_utimensat_time64:
        id = NR_utimensat;
        b[0] = sx(a[0]);
        break;
    case PPC_epoll_create:
        if ((int32_t)a[0] <= 0)
            return -L_EINVAL;
        id = NR_epoll_create1;
        b[0] = 0;
        break;
    case PPC_epoll_create1: id = NR_epoll_create1; break;
    case PPC_epoll_ctl: id = NR_epoll_ctl; break;
    case PPC_epoll_wait:
        id = NR_epoll_pwait;
        b[4] = 0;
        b[5] = 0;
        break;
    case PPC_epoll_pwait: id = NR_epoll_pwait; break;
    case PPC_epoll_pwait2: id = NR_epoll_pwait2; break;
    case PPC_eventfd:
        id = NR_eventfd2;
        b[1] = 0;
        break;
    case PPC_eventfd2: id = NR_eventfd2; break;
    case PPC_signalfd:
        b[3] = 0;
        id = NR_signalfd4;
        break;
    case PPC_signalfd4: id = NR_signalfd4; break;
    case PPC_inotify_init:
        id = NR_inotify_init1;
        b[0] = 0;
        break;
    case PPC_inotify_init1: id = NR_inotify_init1; break;
    case PPC_inotify_add_watch: id = NR_inotify_add_watch; break;
    case PPC_inotify_rm_watch: id = NR_inotify_rm_watch; break;
    case PPC_timerfd_create: id = NR_timerfd_create; break;
    case PPC_timerfd_settime:
        lx_ts32 = true;
        id = NR_timerfd_settime;
        break;
    case PPC_timerfd_settime64: id = NR_timerfd_settime; break;
    case PPC_timerfd_gettime:
        lx_ts32 = true;
        id = NR_timerfd_gettime;
        break;
    case PPC_timerfd_gettime64: id = NR_timerfd_gettime; break;
    default: break;
    }
    return lx_dispatch(c, mem, id, b);
}

int64_t lx_arch_prctl(uint32_t option, const uint64_t a[6])
{
    (void)option;
    (void)a;
    return -L_EINVAL;
}

uint64_t lx_arch_untag(uint64_t a) { return a; }

void lx_arch_untag_as(const lx_px *px) { (void)px; }

void lx_arch_untag_args(uint32_t nr, uint64_t a[6])
{
    (void)nr;
    (void)a;
}
