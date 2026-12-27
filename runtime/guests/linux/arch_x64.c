/**
 * @file arch_x64.c
 * @brief The Linux layer on x86-64: `syscall` entry (number in rax, arguments
 * in rdi, rsi, rdx, r10, r8, r9; rcx and r11 clobbered), the x86-64 system
 * call numbers mapped to the layer's ids, arch_prctl and the FS and GS bases,
 * clone with a TLS pointer, the rt_sigframe with its XSAVE area, a 64-bit
 * initial stack, and a 39-bit guest address space. Registers are reached
 * only through x64.h (the CPU layer).
 */
#include "abi_x64.h"
#include "sys_proc.h"
#include "arch.h"
#include "gorder.h"
#include "lxmisc.h"
#include "compat.h"
#include "sys_fs.h"
#include "sys_keys.h"
#include "vdso_x64.h"
#include "x64.h"

#include <string.h>
#include <time.h>

const char lx_arch_name[] = "x86_64";
const unsigned lx_arch_word = 8;
const bool lx_arch_big = false;
const char lx_arch_platform[] = "x86_64";

enum { MAX_NEST = 64, ADDRESS_BITS = 39 };

static const rl_guest_desc linux_guest = {
    .name = "linux",
    .page_size = L_PAGE,
    .address_bits = ADDRESS_BITS,
    .tick_hz = 1000000000,
};

static rl_x64_regs get_regs(const rl_ctx *c)
{
    rl_x64_regs r;
    rl_x64_regs_get(c, &r);
    return r;
}

int lx_arch_core_init(void) { return rl_core_init(&linux_guest, rl_x64_cpu()); }

int lx_arch_vm_init(rl_vm *vm)
{
    unsigned bits = ADDRESS_BITS;
    if (rl_vm_init(vm, bits, 0) != 0) {
        bits = 36;
        if (rl_vm_init(vm, bits, 0) != 0)
            return -1;
    }
    rl_x64_set_address_bits(bits);
    return 0;
}

/** @brief The trap hook of lifted code: `syscall` is a system call; any other trap is a fault the layer reports and stops on. */
static int trap(rl_ctx *c, uint8_t *mem, uint32_t code)
{
    if (code == RL_X64_TRAP_SYSCALL)
        return rl_syscall(c, mem);
    return rl_guest_fatal(c, "trap", "trap 0x%x at guest pc 0x%llx is not a system call", code, (unsigned long long)c->pc);
}

void lx_arch_install_hooks(void)
{
    rl_x64_set_safepoint_hook(lx_safepoint);
    rl_x64_set_trap_hook(trap);
}

bool lx_arch_trampoline(void) { return rl_x64_trampoline(); }

int lx_arch_call_guest(rl_ctx *c, uint8_t *mem, uint64_t entry) { return rl_x64_call_guest(c, mem, entry); }

int lx_arch_start_guest(rl_ctx *c, uint8_t *mem, uint64_t entry) { return rl_x64_start_guest(c, mem, entry); }

int rl_syscall(rl_ctx *c, uint8_t *mem) { return lx_syscall_entry(c, mem); }

void lx_arch_sys_args(const rl_ctx *c, uint32_t *nr, uint64_t a[6])
{
    rl_x64_regs r = get_regs(c);
    *nr = (uint32_t)r.r[RL_X64_RAX];
    a[0] = r.r[RL_X64_RDI];
    a[1] = r.r[RL_X64_RSI];
    a[2] = r.r[RL_X64_RDX];
    a[3] = r.r[RL_X64_R10];
    a[4] = r.r[RL_X64_R8];
    a[5] = r.r[RL_X64_R9];
}

void lx_arch_sys_result(rl_ctx *c, int64_t v)
{
    rl_x64_regs r = get_regs(c);
    r.r[RL_X64_RAX] = (uint64_t)v;
    r.r[RL_X64_RCX] = r.rip;
    r.r[RL_X64_R11] = r.rflags;
    rl_x64_regs_set(c, &r);
}

void lx_arch_sys_restart(rl_ctx *c, uint32_t nr, const uint64_t a[6])
{
    rl_x64_regs r = get_regs(c);
    r.r[RL_X64_RAX] = nr;
    r.r[RL_X64_RDI] = a[0];
    rl_x64_regs_set(c, &r);
}

void lx_arch_sys_begin(rl_ctx *c) { (void)c; }

bool lx_arch_traces_path(uint32_t nr) { return nr == X64_open || nr == X64_openat || nr == X64_access || nr == X64_stat || nr == X64_newfstatat; }

uint64_t lx_arch_trap_bias(void) { return 0; }

uint64_t lx_arch_sp(const rl_ctx *c) { return get_regs(c).r[RL_X64_RSP]; }

void lx_arch_set_sp(rl_ctx *c, uint64_t sp)
{
    rl_x64_regs r = get_regs(c);
    r.r[RL_X64_RSP] = sp;
    rl_x64_regs_set(c, &r);
}

uint64_t lx_arch_pc(const rl_ctx *c) { return get_regs(c).rip; }

void lx_arch_set_pc(rl_ctx *c, uint64_t pc)
{
    rl_x64_regs r = get_regs(c);
    r.rip = pc;
    rl_x64_regs_set(c, &r);
}

uint64_t lx_arch_after_trap(const rl_ctx *c) { return get_regs(c).rip; }

/** @brief Bytes of the XSAVE area a frame carries: the legacy region alone, or with the AVX component. */
static uint32_t xsave_bytes(void) { return (rl_x64_xcr0() & RL_X64_XF_AVX) ? X64_XSAVE_AVX_BYTES : X64_XSAVE_SSE_BYTES; }

/** @brief Bytes the kernel reports as the smallest signal stack (AT_MINSIGSTKSZ): the frame, its XSAVE area and alignment. */
static uint64_t min_sigstack(void) { return X64_FRAME_BYTES + xsave_bytes() + 4 + 64 + 8 + 16; }

size_t lx_arch_aux_extra(const rl_linux_program *p, uint64_t (*out)[2])
{
    size_t n = 0;
    out[n][0] = L_AT_HWCAP;
    out[n++][1] = p->hwcap;
    out[n][0] = L_AT_HWCAP2;
    out[n++][1] = 0;
    out[n][0] = L_AT_MINSIGSTKSZ;
    out[n++][1] = min_sigstack();
    if (p->vdso_base) {
        out[n][0] = X64_AT_SYSINFO_EHDR;
        out[n++][1] = p->vdso_base;
    }
    return n;
}

/**
 * @brief Maps the vDSO image at the program's vdso_base when the build did not
 * lift it as a module: each PT_LOAD segment's file bytes at its address, the
 * pages read and execute.
 */
int lx_arch_map_extra(void)
{
    uint64_t base = lx.prog ? lx.prog->vdso_base : 0;
    if (!base)
        return 0;
    for (uint32_t i = 0; i < lx.prog->module_count; i++)
        if (lx.prog->modules[i].role == RL_LINUX_VDSO)
            return 0;
    const uint8_t *img = lx_x64_vdso_image();
    uint16_t phnum;
    uint64_t phoff;
    memcpy(&phoff, img + 32, 8);
    memcpy(&phnum, img + 56, 2);
    if (lx_map(base, LX_X64_VDSO_SPAN, L_PROT_READ | L_PROT_WRITE) != 0)
        return -1;
    for (uint16_t i = 0; i < phnum; i++) {
        const uint8_t *ph = img + phoff + 56u * i;
        uint32_t type;
        uint64_t off, vaddr, filesz;
        memcpy(&type, ph, 4);
        memcpy(&off, ph + 8, 8);
        memcpy(&vaddr, ph + 16, 8);
        memcpy(&filesz, ph + 32, 8);
        if (type == 1 && filesz)
            rl_vm_kernel_write(&lx.vm, base + vaddr, img + off, filesz);
    }
    return rl_vm_set(&lx.vm, base, LX_X64_VDSO_SPAN, RL_VM_RX, 1, RL_VM_KEEP);
}

uint64_t lx_arch_space_top(const rl_vm *vm) { return vm->size; }

uint64_t lx_arch_frame_bytes(void) { return X64_REDZONE + X64_FRAME_BYTES + xsave_bytes() + 4 + 64 + 16 + 8; }

/**
 * @brief The frame's address for a handler entered with stack pointer sp:
 * the kernel steps over the red zone, puts the XSAVE area at a 64-byte
 * boundary below it, then the rt_sigframe so that the stack pointer on
 * handler entry plus 8 is 16-byte aligned.
 */
uint64_t lx_arch_frame_place(uint64_t sp)
{
    uint64_t fp = (sp - X64_REDZONE - xsave_bytes() - 4) & ~63ull;
    return ((fp - X64_FRAME_BYTES) & ~15ull) - 8;
}

/** @brief The XSAVE area's address for the frame at frame: the 64-byte boundary at or above its end. */
static uint64_t xsave_at(uint64_t frame) { return (frame + 8 + X64_FRAME_BYTES + 63) & ~63ull; }

static uint32_t rd32(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static uint64_t rd64(const uint8_t *p)
{
    uint64_t v;
    memcpy(&v, p, 8);
    return v;
}

static void wr64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }

static void wr32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }

static void wr16(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); }

/** @brief Writes the XSAVE area of c at f: the FXSAVE image with the software-reserved bytes, the header and the AVX component, then the trailing magic. */
static void pack_xsave(uint8_t *f, const rl_ctx *c)
{
    uint32_t size = xsave_bytes();
    memset(f, 0, size + 4);
    rl_x64_fx_get(c, f);
    uint64_t features = rl_x64_xcr0() & (RL_X64_XF_X87 | RL_X64_XF_SSE | RL_X64_XF_AVX);
    wr32(f + X64_FX_SW_RESERVED, X64_FP_XSTATE_MAGIC1);
    wr32(f + X64_FX_SW_RESERVED + 4, size + 4);
    wr64(f + X64_FX_SW_RESERVED + 8, features);
    wr32(f + X64_FX_SW_RESERVED + 16, size);
    if (size > X64_XSAVE_SSE_BYTES) {
        wr64(f + X64_XSAVE_HEADER, features);
        rl_x64_ymmh_get(c, f + X64_XSAVE_YMMH);
    }
    wr32(f + size, X64_FP_XSTATE_MAGIC2);
}

int lx_arch_frame_build(rl_ctx *c, uint8_t *mem, uint64_t frame, int sig, const lx_pending_sig *p, const lx_sigaction *act, uint64_t resume)
{
    if (!(act->flags & L_SA_RESTORER))
        return -1;
    rl_x64_regs r = get_regs(c);
    uint8_t *f = mem + frame;
    uint64_t fp = xsave_at(frame);
    memset(f, 0, X64_FRAME_BYTES);
    pack_xsave(mem + fp, c);
    wr64(f, act->restorer);
    uint8_t *uc = f + X64_FRAME_UC;
    wr64(uc + X64_UC_FLAGS, X64_UC_FP_XSTATE | X64_UC_SIGCONTEXT_SS);
    int32_t ss_flags = lx_cur()->on_altstack ? L_SS_ONSTACK : (lx_cur()->altstack_size ? 0 : L_SS_DISABLE);
    wr64(uc + X64_UC_STACK, lx_cur()->altstack_sp);
    wr32(uc + X64_UC_STACK + 8, (uint32_t)ss_flags);
    wr64(uc + X64_UC_STACK + 16, lx_cur()->altstack_size);
    wr64(uc + X64_UC_SIGMASK, lx_cur()->blocked);
    uint8_t *sc = uc + X64_UC_MCONTEXT;
    static const struct {
        unsigned off, reg;
    } map[] = {
        { X64_SC_R8, RL_X64_R8 },   { X64_SC_R9, RL_X64_R9 },   { X64_SC_R10, RL_X64_R10 }, { X64_SC_R11, RL_X64_R11 },
        { X64_SC_R12, RL_X64_R12 }, { X64_SC_R13, RL_X64_R13 }, { X64_SC_R14, RL_X64_R14 }, { X64_SC_R15, RL_X64_R15 },
        { X64_SC_RDI, RL_X64_RDI }, { X64_SC_RSI, RL_X64_RSI }, { X64_SC_RBP, RL_X64_RBP }, { X64_SC_RBX, RL_X64_RBX },
        { X64_SC_RDX, RL_X64_RDX }, { X64_SC_RAX, RL_X64_RAX }, { X64_SC_RCX, RL_X64_RCX }, { X64_SC_RSP, RL_X64_RSP },
    };
    for (unsigned i = 0; i < sizeof map / sizeof map[0]; i++)
        wr64(sc + map[i].off, r.r[map[i].reg]);
    wr64(sc + X64_SC_RIP, resume);
    wr64(sc + X64_SC_EFLAGS, r.rflags);
    wr16(sc + X64_SC_CS, r.cs);
    wr16(sc + X64_SC_GS, r.gs);
    wr16(sc + X64_SC_FS, r.fs);
    wr16(sc + X64_SC_SS, r.ss);
    wr64(sc + X64_SC_OLDMASK, 0);
    wr64(sc + X64_SC_FPSTATE, fp);
    uint8_t *info = f + X64_FRAME_INFO;
    lx_pending_siginfo(p, sig, info);
    r.r[RL_X64_RSP] = frame;
    r.r[RL_X64_RAX] = 0;
    r.r[RL_X64_RDI] = (uint64_t)sig;
    r.r[RL_X64_RSI] = frame + X64_FRAME_INFO;
    r.r[RL_X64_RDX] = frame + X64_FRAME_UC;
    r.rflags &= ~(uint64_t)(0x100u | 0x400u | 0x40000u);
    rl_x64_regs_set(c, &r);
    return 0;
}

uint64_t lx_arch_frame_restore(rl_ctx *c, uint8_t *mem, uint64_t frame, uint64_t *mask)
{
    const uint8_t *f = mem + frame;
    const uint8_t *uc = f + X64_FRAME_UC;
    const uint8_t *sc = uc + X64_UC_MCONTEXT;
    rl_x64_regs r = get_regs(c);
    static const struct {
        unsigned off, reg;
    } map[] = {
        { X64_SC_R8, RL_X64_R8 },   { X64_SC_R9, RL_X64_R9 },   { X64_SC_R10, RL_X64_R10 }, { X64_SC_R11, RL_X64_R11 },
        { X64_SC_R12, RL_X64_R12 }, { X64_SC_R13, RL_X64_R13 }, { X64_SC_R14, RL_X64_R14 }, { X64_SC_R15, RL_X64_R15 },
        { X64_SC_RDI, RL_X64_RDI }, { X64_SC_RSI, RL_X64_RSI }, { X64_SC_RBP, RL_X64_RBP }, { X64_SC_RBX, RL_X64_RBX },
        { X64_SC_RDX, RL_X64_RDX }, { X64_SC_RAX, RL_X64_RAX }, { X64_SC_RCX, RL_X64_RCX }, { X64_SC_RSP, RL_X64_RSP },
    };
    for (unsigned i = 0; i < sizeof map / sizeof map[0]; i++)
        r.r[map[i].reg] = rd64(sc + map[i].off);
    r.rflags = (r.rflags & ~(uint64_t)X64_EFLAGS_USER) | (rd64(sc + X64_SC_EFLAGS) & X64_EFLAGS_USER);
    uint64_t rip = rd64(sc + X64_SC_RIP);
    uint64_t fp = rd64(sc + X64_SC_FPSTATE);
    if (fp) {
        uint8_t hdr[X64_XSAVE_YMMH];
        if (lx_get(hdr, fp, sizeof hdr)) {
            rl_x64_fx_set(c, hdr);
            uint64_t bv = rd64(hdr + X64_XSAVE_HEADER);
            uint8_t ymmh[256];
            if (rd32(hdr + X64_FX_SW_RESERVED) == X64_FP_XSTATE_MAGIC1 && (rd64(hdr + X64_FX_SW_RESERVED + 8) & RL_X64_XF_AVX) &&
                (rl_x64_xcr0() & RL_X64_XF_AVX) && lx_get(ymmh, fp + X64_XSAVE_YMMH, sizeof ymmh)) {
                if (!(bv & RL_X64_XF_AVX))
                    memset(ymmh, 0, sizeof ymmh);
                rl_x64_ymmh_set(c, ymmh);
            }
        }
    }
    r.rip = rip;
    rl_x64_regs_set(c, &r);
    *mask = rd64(uc + X64_UC_SIGMASK);
    return rip;
}

void lx_arch_redirect(rl_ctx *c, uint64_t resume_from) { lx_arch_set_pc(c, resume_from); }

int lx_arch_clone_regs(rl_ctx *n, const rl_ctx *c, uint64_t flags, const uint64_t a[6])
{
    rl_x64_regs r = get_regs(c);
    if (flags & L_CLONE_SETTLS)
        r.fs_base = a[4];
    uint8_t fx[512], ymmh[256];
    rl_x64_fx_get(c, fx);
    rl_x64_fx_set(n, fx);
    rl_x64_ymmh_get(c, ymmh);
    rl_x64_ymmh_set(n, ymmh);
    r.r[RL_X64_RAX] = 0;
    r.r[RL_X64_RCX] = r.rip;
    r.r[RL_X64_R11] = r.rflags;
    if (a[1])
        r.r[RL_X64_RSP] = a[1];
    rl_x64_regs_set(n, &r);
    return 0;
}

unsigned lx_arch_clone_ctid_arg(void) { return 3; }

/* no GDB register set for x86-64 yet: the server stays off for x86-64 programs */
const struct rl_gdb_cpu *lx_arch_gdb(void) { return NULL; }

int lx_arch_fork_regs(rl_ctx *c, uint64_t flags, const uint64_t a[6])
{
    rl_x64_regs r = get_regs(c);
    if (flags & L_CLONE_SETTLS)
        r.fs_base = a[4];
    if (a[1])
        r.r[RL_X64_RSP] = a[1];
    rl_x64_regs_set(c, &r);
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
    rl_x64_regs r;
    memset(&r, 0, sizeof r);
    r.r[RL_X64_RSP] = sp;
    r.rip = entry;
    r.rflags = 0x202;
    r.cs = 0x33;
    r.ss = 0x2b;
    rl_x64_regs_set(c, &r);
}

/** @brief arch_prctl: the FS and GS bases and the CPUID-faulting query. */
static int64_t sys_arch_prctl(rl_ctx *c, uint64_t code, uint64_t arg)
{
    rl_x64_regs r = get_regs(c);
    switch (code) {
    case X64_ARCH_SET_FS:
    case X64_ARCH_SET_GS:
        if (arg >= (1ull << 47))
            return -L_EPERM;
        if (code == X64_ARCH_SET_FS)
            r.fs_base = arg;
        else
            r.gs_base = arg;
        rl_x64_regs_set(c, &r);
        return 0;
    case X64_ARCH_GET_FS:
        return lx_put(arg, &r.fs_base, 8) ? 0 : -L_EFAULT;
    case X64_ARCH_GET_GS:
        return lx_put(arg, &r.gs_base, 8) ? 0 : -L_EFAULT;
    case X64_ARCH_GET_CPUID:
        return 1;
    case X64_ARCH_SET_CPUID:
        return arg == 1 ? 0 : -L_ENODEV;
    default:
        return -L_EINVAL;
    }
}

static uint32_t open_flags(uint32_t f)
{
    uint32_t o = f & ~(uint32_t)(X64_O_DIRECT | X64_O_LARGEFILE | X64_O_DIRECTORY | X64_O_NOFOLLOW);
    if (f & X64_O_DIRECT)
        o |= L_O_DIRECT;
    if (f & X64_O_LARGEFILE)
        o |= L_O_LARGEFILE;
    if (f & X64_O_DIRECTORY)
        o |= L_O_DIRECTORY;
    if (f & X64_O_NOFOLLOW)
        o |= L_O_NOFOLLOW;
    return o;
}

static uint32_t open_flags_back(uint32_t f)
{
    uint32_t o = f & ~(uint32_t)(L_O_DIRECT | L_O_LARGEFILE | L_O_DIRECTORY | L_O_NOFOLLOW);
    if (f & L_O_DIRECT)
        o |= X64_O_DIRECT;
    if (f & L_O_LARGEFILE)
        o |= X64_O_LARGEFILE;
    if (f & L_O_DIRECTORY)
        o |= X64_O_DIRECTORY;
    if (f & L_O_NOFOLLOW)
        o |= X64_O_NOFOLLOW;
    return o;
}

/** @brief openat2 with open_how's flags in the x86 values. */
static int64_t openat2_x86(rl_ctx *c, uint8_t *mem, const uint64_t a[6]) { return lx_openat2(c, mem, a, open_flags); }

int64_t lx_arch_syscall(rl_ctx *c, uint8_t *mem, uint32_t nr, const uint64_t a[6])
{
    uint64_t b[6];
    memcpy(b, a, sizeof b);
    uint32_t id = NR_unmapped | nr;
    const uint64_t cwd = (uint64_t)(int64_t)L_AT_FDCWD;
    /* coverage:region linux/syscalls-x86_64 via=linux/syscalls-arm64@id */
    switch (nr) {
    case X64_exit: id = NR_exit; break;
    case X64_exit_group: id = NR_exit_group; break;
    case X64_read: id = NR_read; break;
    case X64_write: id = NR_write; break;
    case X64_close: id = NR_close; break;
    case X64_open:
        id = NR_openat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = open_flags((uint32_t)a[1]);
        b[3] = a[2];
        break;
    case X64_openat:
        id = NR_openat;
        b[2] = open_flags((uint32_t)a[2]);
        break;
    case X64_lseek: id = NR_lseek; break;
    case X64_pread64: id = NR_pread64; break;
    case X64_pwrite64: id = NR_pwrite64; break;
    case X64_ftruncate: id = NR_ftruncate; break;
    case X64_readv: id = NR_readv; break;
    case X64_writev: id = NR_writev; break;
    case X64_stat:
    case X64_lstat:
        id = NR_newfstatat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = a[1];
        b[3] = nr == X64_lstat ? L_AT_SYMLINK_NOFOLLOW : 0;
        break;
    case X64_fstat: id = NR_fstat; break;
    case X64_newfstatat: id = NR_newfstatat; break;
    case X64_statx: id = NR_statx; break;
    case X64_access:
        id = NR_faccessat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = a[1];
        b[3] = 0;
        break;
    case X64_faccessat:
        id = NR_faccessat;
        b[3] = 0;
        break;
    case X64_mkdir:
        id = NR_mkdirat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = a[1];
        break;
    case X64_mkdirat: id = NR_mkdirat; break;
    case X64_unlink:
    case X64_rmdir:
        id = NR_unlinkat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = nr == X64_rmdir ? L_AT_REMOVEDIR : 0;
        break;
    case X64_unlinkat: id = NR_unlinkat; break;
    case X64_rename:
        id = NR_renameat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = cwd;
        b[3] = a[1];
        break;
    case X64_renameat: id = NR_renameat; break;
    case X64_readlink:
        id = NR_readlinkat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = a[1];
        b[3] = a[2];
        break;
    case X64_readlinkat: id = NR_readlinkat; break;
    case X64_chmod:
        id = NR_fchmodat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = a[1];
        b[3] = 0;
        break;
    case X64_fchmodat:
        id = NR_fchmodat;
        b[3] = 0;
        break;
    case X64_chdir: id = NR_chdir; break;
    case X64_getcwd: id = NR_getcwd; break;
    case X64_dup: id = NR_dup; break;
    case X64_dup2:
        if (a[0] == a[1])
            return lx_dispatch(c, mem, NR_fcntl, (uint64_t[6]){ a[0], L_F_GETFD, 0, 0, 0, 0 }) < 0 ? -L_EBADF : (int64_t)a[1];
        id = NR_dup3;
        b[2] = 0;
        break;
    case X64_dup3: id = NR_dup3; break;
    case X64_pipe:
        id = NR_pipe2;
        b[1] = 0;
        break;
    case X64_pipe2: id = NR_pipe2; break;
    case X64_ioctl: id = NR_ioctl; break;
    case X64_umask: id = NR_umask; break;
    case X64_fsync: id = NR_fsync; break;
    case X64_fdatasync: id = NR_fdatasync; break;
    case X64_getdents64: id = NR_getdents64; break;
    case X64_fcntl: {
        id = NR_fcntl;
        if (a[1] == L_F_SETFL)
            b[2] = open_flags((uint32_t)a[2]);
        int64_t r = lx_dispatch(c, mem, id, b);
        return a[1] == L_F_GETFL && r >= 0 ? (int64_t)open_flags_back((uint32_t)r) : r;
    }
    case X64_poll: id = NR_poll_ms; break;
    case X64_ppoll: id = NR_ppoll; break;
    case X64_pselect6: id = NR_pselect6; break;
    case X64_getitimer: id = NR_getitimer; break;
    case X64_setitimer: id = NR_setitimer; break;
    case X64_brk: id = NR_brk; break;
    case X64_mmap: id = NR_mmap; break;
    case X64_munmap: id = NR_munmap; break;
    case X64_mprotect: id = NR_mprotect; break;
    case X64_mremap: id = NR_mremap; break;
    case X64_madvise: id = NR_madvise; break;
    case X64_sendmmsg: id = NR_sendmmsg; break;
    case X64_recvmmsg: id = NR_recvmmsg; break;
    case X64_timer_create: id = NR_timer_create; break;
    case X64_timer_settime: id = NR_timer_settime; break;
    case X64_timer_gettime: id = NR_timer_gettime; break;
    case X64_timer_getoverrun: id = NR_timer_getoverrun; break;
    case X64_timer_delete: id = NR_timer_delete; break;
    case X64_clock_settime: id = NR_clock_settime; break;
    case X64_clock_adjtime: id = NR_clock_adjtime; break;
    case X64_adjtimex: id = NR_adjtimex; break;
    case X64_settimeofday: id = NR_settimeofday; break;
    case X64_alarm: id = NR_lx_alarm; break;
    case X64_utime: id = NR_lx_utime; break;
    case X64_utimes: id = NR_lx_utimes; break;
    case X64_futimesat: id = NR_lx_futimesat; break;
    case X64_msync: id = NR_msync; break;
    case X64_mincore: id = NR_mincore; break;
    case X64_mlock: id = NR_mlock; break;
    case X64_munlock: id = NR_munlock; break;
    case X64_mlockall: id = NR_mlockall; break;
    case X64_munlockall: id = NR_munlockall; break;
    case X64_readahead: id = NR_readahead; break;
    case X64_remap_file_pages: id = NR_remap_file_pages; break;
    case X64_fadvise64: id = NR_fadvise64; break;
    case X64_mbind: id = NR_mbind; break;
    case X64_shmget: id = NR_shmget; break;
    case X64_shmat: id = NR_shmat; break;
    case X64_shmctl: id = NR_shmctl; break;
    case X64_semget: id = NR_semget; break;
    case X64_semop: id = NR_semop; break;
    case X64_semctl: id = NR_semctl; break;
    case X64_shmdt: id = NR_shmdt; break;
    case X64_msgget: id = NR_msgget; break;
    case X64_msgsnd: id = NR_msgsnd; break;
    case X64_msgrcv: id = NR_msgrcv; break;
    case X64_msgctl: id = NR_msgctl; break;
    case X64_semtimedop: id = NR_semtimedop; break;
    case X64_mq_open: id = NR_mq_open; break;
    case X64_mq_unlink: id = NR_mq_unlink; break;
    case X64_mq_timedsend: id = NR_mq_timedsend; break;
    case X64_mq_timedreceive: id = NR_mq_timedreceive; break;
    case X64_mq_notify: id = NR_mq_notify; break;
    case X64_mq_getsetattr: id = NR_mq_getsetattr; break;
    case X64_set_mempolicy: id = NR_set_mempolicy; break;
    case X64_get_mempolicy: id = NR_get_mempolicy; break;
    case X64_migrate_pages: id = NR_migrate_pages; break;
    case X64_move_pages: id = NR_move_pages; break;
    case X64_membarrier: id = NR_membarrier; break;
    case X64_mlock2: id = NR_mlock2; break;
    case X64_pkey_mprotect: id = NR_pkey_mprotect; break;
    case X64_pkey_alloc: id = NR_pkey_alloc; break;
    case X64_pkey_free: id = NR_pkey_free; break;
    case X64_process_madvise: id = NR_process_madvise; break;
    case X64_process_mrelease: id = NR_process_mrelease; break;
    case X64_set_mempolicy_home_node: id = NR_set_mempolicy_home_node; break;
    case X64_cachestat: id = NR_cachestat; break;
    case X64_map_shadow_stack: id = NR_map_shadow_stack; break;
    case X64_mseal: id = NR_mseal; break;
    case X64_clone: id = NR_clone; break;
    case X64_pause:
        id = NR_ppoll;
        b[0] = b[1] = b[2] = b[3] = 0;
        b[4] = 8;
        break;
    case X64_fork:
        id = NR_clone;
        b[0] = L_SIGCHLD;
        b[1] = 0;
        break;
    case X64_vfork:
        id = NR_clone;
        b[0] = L_CLONE_VM | L_CLONE_VFORK | L_SIGCHLD;
        b[1] = 0;
        break;
    case X64_clone3: id = NR_clone3; break;
    case X64_rseq: id = NR_rseq; break;
    case X64_rt_sigreturn: id = NR_rt_sigreturn; break;
    case X64_rt_sigaction: id = NR_rt_sigaction; break;
    case X64_rt_sigprocmask: id = NR_rt_sigprocmask; break;
    case X64_rt_sigpending: id = NR_rt_sigpending; break;
    case X64_rt_sigsuspend: id = NR_rt_sigsuspend; break;
    case X64_rt_sigtimedwait: id = NR_rt_sigtimedwait; break;
    case X64_sigaltstack: id = NR_sigaltstack; break;
    case X64_kill: id = NR_kill; break;
    case X64_tkill: id = NR_tkill; break;
    case X64_tgkill: id = NR_tgkill; break;
    case X64_getpid: id = NR_getpid; break;
    case X64_getppid: id = NR_getppid; break;
    case X64_gettid: id = NR_gettid; break;
    case X64_getuid: id = NR_getuid; break;
    case X64_geteuid: id = NR_geteuid; break;
    case X64_getgid: id = NR_getgid; break;
    case X64_getegid: id = NR_getegid; break;
    case X64_uname: id = NR_uname; break;
    case X64_sysinfo: id = NR_sysinfo; break;
    case X64_times: id = NR_times; break;
    case X64_getrusage: id = NR_getrusage; break;
    case X64_wait4: id = NR_wait4; break;
    case X64_getrandom: id = NR_getrandom; break;
    case X64_prctl: id = NR_prctl; break;
    case X64_seccomp: id = NR_seccomp; break;
    case X64_ptrace: id = NR_ptrace; break;
    case X64_arch_prctl: return sys_arch_prctl(c, a[0], a[1]);
    case X64_sched_yield: id = NR_sched_yield; break;
    case X64_sched_getaffinity: id = NR_sched_getaffinity; break;
    case X64_set_tid_address: id = NR_set_tid_address; break;
    case X64_set_robust_list: id = NR_set_robust_list; break;
    case X64_get_robust_list: id = NR_get_robust_list; break;
    case X64_getrlimit: id = NR_getrlimit; break;
    case X64_setrlimit: id = NR_setrlimit; break;
    case X64_prlimit64: id = NR_prlimit64; break;
    case X64_gettimeofday: id = NR_gettimeofday; break;
    case X64_time: {
        int64_t t = (int64_t)time(NULL);
        if (a[0] && !lx_put(a[0], &t, 8))
            return -L_EFAULT;
        return t;
    }
    case X64_clock_gettime: id = NR_clock_gettime; break;
    case X64_clock_getres: id = NR_clock_getres; break;
    case X64_nanosleep: id = NR_nanosleep; break;
    case X64_clock_nanosleep: id = NR_clock_nanosleep; break;
    case X64_futex: id = NR_futex; break;
    case X64_futex_waitv: id = NR_futex_waitv; break;
    case X64_futex_wake: id = NR_futex_wake; break;
    case X64_futex_wait: id = NR_futex_wait; break;
    case X64_futex_requeue: id = NR_futex_requeue; break;
    case X64_utimensat: id = NR_utimensat; break;
    case X64_epoll_create1: id = NR_epoll_create1; break;
    case X64_epoll_ctl: id = NR_epoll_ctl; break;
    case X64_epoll_wait:
        id = NR_epoll_pwait;
        b[4] = 0;
        b[5] = 0;
        break;
    case X64_epoll_pwait: id = NR_epoll_pwait; break;
    case X64_eventfd2: id = NR_eventfd2; break;
    case X64_timerfd_create: id = NR_timerfd_create; break;
    case X64_timerfd_settime: id = NR_timerfd_settime; break;
    case X64_timerfd_gettime: id = NR_timerfd_gettime; break;
    case X64_socket: id = NR_socket; break;
    case X64_connect: id = NR_connect; break;
    case X64_accept: id = NR_accept; break;
    case X64_sendto: id = NR_sendto; break;
    case X64_recvfrom: id = NR_recvfrom; break;
    case X64_sendmsg: id = NR_sendmsg; break;
    case X64_recvmsg: id = NR_recvmsg; break;
    case X64_shutdown: id = NR_shutdown; break;
    case X64_bind: id = NR_bind; break;
    case X64_listen: id = NR_listen; break;
    case X64_getsockname: id = NR_getsockname; break;
    case X64_getpeername: id = NR_getpeername; break;
    case X64_socketpair: id = NR_socketpair; break;
    case X64_setsockopt: id = NR_setsockopt; break;
    case X64_getsockopt: id = NR_getsockopt; break;
    case X64_execve: id = NR_execve; break;
    case X64_execveat: id = NR_execveat; break;
    case X64_getresuid: id = NR_getresuid; break;
    case X64_getresgid: id = NR_getresgid; break;
    case X64_sched_getscheduler: id = NR_sched_getscheduler; break;
    case X64_inotify_add_watch: id = NR_inotify_add_watch; break;
    case X64_inotify_rm_watch: id = NR_inotify_rm_watch; break;
    case X64_accept4: id = NR_accept4; break;
    case X64_inotify_init1: id = NR_inotify_init1; break;
    case X64_sendfile: id = NR_sendfile; break;
    case X64_fchmod: id = NR_fchmod; break;
    case X64_fchown: id = NR_fchown; break;
    case X64_statfs: id = NR_statfs; break;
    case X64_fstatfs: id = NR_fstatfs; break;
    case X64_setxattr: id = NR_setxattr; break;
    case X64_lsetxattr: id = NR_lsetxattr; break;
    case X64_fsetxattr: id = NR_fsetxattr; break;
    case X64_getxattr: id = NR_getxattr; break;
    case X64_lgetxattr: id = NR_lgetxattr; break;
    case X64_fgetxattr: id = NR_fgetxattr; break;
    case X64_listxattr: id = NR_listxattr; break;
    case X64_llistxattr: id = NR_llistxattr; break;
    case X64_flistxattr: id = NR_flistxattr; break;
    case X64_removexattr: id = NR_removexattr; break;
    case X64_lremovexattr: id = NR_lremovexattr; break;
    case X64_fremovexattr: id = NR_fremovexattr; break;
    case X64_mknodat: id = NR_mknodat; break;
    case X64_fchownat: id = NR_fchownat; break;
    case X64_linkat: id = NR_linkat; break;
    case X64_symlinkat: id = NR_symlinkat; break;
    case X64_memfd_create: id = NR_memfd_create; break;
    case X64_close_range: id = NR_close_range; break;
    case X64_fchmodat2: id = NR_fchmodat2; break;
    case X64_creat:
        id = NR_openat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = L_O_CREAT | L_O_WRONLY | L_O_TRUNC;
        b[3] = a[1];
        break;
    case X64_link:
        id = NR_linkat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = cwd;
        b[3] = a[1];
        b[4] = 0;
        break;
    case X64_symlink:
        id = NR_symlinkat;
        b[1] = cwd;
        b[2] = a[1];
        break;
    case X64_chown:
    case X64_lchown:
        id = NR_fchownat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = a[1];
        b[3] = a[2];
        b[4] = nr == X64_lchown ? L_AT_SYMLINK_NOFOLLOW : 0;
        break;
    case X64_mknod:
        id = NR_mknodat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = a[1];
        b[3] = a[2];
        break;
    case X64_epoll_create:
        if ((int32_t)a[0] <= 0)
            return -L_EINVAL;
        id = NR_epoll_create1;
        b[0] = 0;
        break;
    case X64_inotify_init:
        id = NR_inotify_init1;
        b[0] = 0;
        break;
    case X64_truncate: id = NR_truncate; break;
    case X64_fchdir: id = NR_fchdir; break;
    case X64_chroot: id = NR_chroot; break;
    case X64_sync: id = NR_sync; break;
    case X64_sync_file_range: id = NR_sync_file_range; break;
    case X64_fallocate: id = NR_fallocate; break;
    case X64_syncfs: id = NR_syncfs; break;
    case X64_renameat2: id = NR_renameat2; break;
    case X64_faccessat2: id = NR_faccessat2; break;
    case X64_select: return lx_io_call(lx_fs_select, c, mem, a);
    case X64_getdents: return lx_fs_getdents(c, mem, a);
    case X64_ustat: return lx_io_call(lx_fs_ustat, c, mem, a);
    case X64_sysfs: return lx_fs_sysfs(c, mem, a);
    case X64_setfsuid: id = NR_setfsuid; break;
    case X64_setfsgid: id = NR_setfsgid; break;
    case X64_preadv: id = NR_preadv; break;
    case X64_pwritev: id = NR_pwritev; break;
    case X64_preadv2: id = NR_preadv2; break;
    case X64_pwritev2: id = NR_pwritev2; break;
    case X64_openat2: return lx_io_call(openat2_x86, c, mem, a);
    case X64_splice:
        id = NR_splice;
        break;
    case X64_tee: id = NR_tee; break;
    case X64_vmsplice: id = NR_vmsplice; break;
    case X64_copy_file_range: id = NR_copy_file_range; break;
    case X64_epoll_pwait2: id = NR_epoll_pwait2; break;
    case X64_io_setup: id = NR_io_setup; break;
    case X64_io_destroy: id = NR_io_destroy; break;
    case X64_io_getevents: id = NR_io_getevents; break;
    case X64_io_submit: id = NR_io_submit; break;
    case X64_io_cancel: id = NR_io_cancel; break;
    case X64_io_pgetevents: id = NR_io_pgetevents; break;
    case X64_ioprio_set: id = NR_ioprio_set; break;
    case X64_ioprio_get: id = NR_ioprio_get; break;
    case X64_signalfd:
        id = NR_signalfd4;
        b[3] = 0;
        break;
    case X64_signalfd4:
        id = NR_signalfd4;
        break;
    case X64_pidfd_open: id = NR_pidfd_open; break;
    case X64_pidfd_getfd: id = NR_pidfd_getfd; break;
    case X64_pivot_root: id = NR_pivot_root; break;
    case X64_fanotify_init: id = NR_fanotify_init; break;
    case X64_fanotify_mark: id = NR_fanotify_mark; break;
    case X64_process_vm_readv: id = NR_process_vm_readv; break;
    case X64_process_vm_writev: id = NR_process_vm_writev; break;
    case X64_userfaultfd: id = NR_userfaultfd; break;
    case X64_memfd_secret: id = NR_memfd_secret; break;
    case X64_perf_event_open: id = NR_perf_event_open; break;
    case X64_kexec_file_load: id = NR_kexec_file_load; break;
    case X64_io_uring_setup: id = NR_io_uring_setup; break;
    case X64_io_uring_enter: id = NR_io_uring_enter; break;
    case X64_io_uring_register: id = NR_io_uring_register; break;
    case X64_landlock_create_ruleset: id = NR_landlock_create_ruleset; break;
    case X64_landlock_add_rule: id = NR_landlock_add_rule; break;
    case X64_landlock_restrict_self: id = NR_landlock_restrict_self; break;
    case X64_lsm_get_self_attr: id = NR_lsm_get_self_attr; break;
    case X64_lsm_set_self_attr: id = NR_lsm_set_self_attr; break;
    case X64_lsm_list_modules: id = NR_lsm_list_modules; break;
    case X64_name_to_handle_at: id = NR_name_to_handle_at; break;
    case X64_open_by_handle_at: id = NR_open_by_handle_at; break;
    case X64_open_tree: id = NR_open_tree; break;
    case X64_statmount: id = NR_statmount; break;
    case X64_listmount: id = NR_listmount; break;
    case X64_setxattrat: id = NR_setxattrat; break;
    case X64_getxattrat: id = NR_getxattrat; break;
    case X64_listxattrat: id = NR_listxattrat; break;
    case X64_removexattrat: id = NR_removexattrat; break;
    case X64_open_tree_attr: id = NR_open_tree_attr; break;
    case X64_file_getattr: id = NR_file_getattr; break;
    case X64_file_setattr: id = NR_file_setattr; break;
    case X64_quotactl: id = NR_quotactl; break;
    case X64_quotactl_fd: id = NR_quotactl_fd; break;
    case X64_mount: id = NR_mount; break;
    case X64_umount2: id = NR_umount2; break;
    case X64_swapon: id = NR_swapon; break;
    case X64_swapoff: id = NR_swapoff; break;
    case X64_move_mount: id = NR_move_mount; break;
    case X64_fsopen: id = NR_fsopen; break;
    case X64_fsconfig: id = NR_fsconfig; break;
    case X64_fsmount: id = NR_fsmount; break;
    case X64_fspick: id = NR_fspick; break;
    case X64_mount_setattr: id = NR_mount_setattr; break;
    case X64_eventfd:
        id = NR_eventfd2;
        b[1] = 0;
        break;
    case X64_setuid: id = NR_setuid; break;
    case X64_setgid: id = NR_setgid; break;
    case X64_setreuid: id = NR_setreuid; break;
    case X64_setregid: id = NR_setregid; break;
    case X64_setresuid: id = NR_setresuid; break;
    case X64_setresgid: id = NR_setresgid; break;
    case X64_getgroups: id = NR_getgroups; break;
    case X64_setgroups: id = NR_setgroups; break;
    case X64_capget: id = NR_capget; break;
    case X64_capset: id = NR_capset; break;
    case X64_setpgid: id = NR_setpgid; break;
    case X64_getpgrp:
        id = NR_getpgid;
        b[0] = 0;
        break;
    case X64_setsid: id = NR_setsid; break;
    case X64_getpgid: id = NR_getpgid; break;
    case X64_getsid: id = NR_getsid; break;
    case X64_getpriority: id = NR_getpriority; break;
    case X64_setpriority: id = NR_setpriority; break;
    case X64_waitid: id = NR_waitid; break;
    case X64_rt_sigqueueinfo: id = NR_rt_sigqueueinfo; break;
    case X64_flock: id = NR_flock; break;
    case X64_unshare: id = NR_unshare; break;
    case X64_setns: id = NR_setns; break;
    case X64_kcmp: id = NR_kcmp; break;
    case X64_bpf: id = NR_bpf; break;
    case X64_sethostname: id = NR_sethostname; break;
    case X64_setdomainname: id = NR_setdomainname; break;
    case X64_vhangup: id = NR_vhangup; break;
    case X64_acct: id = NR_acct; break;
    case X64_reboot: id = NR_reboot; break;
    case X64_syslog: id = NR_syslog; break;
    case X64_init_module: id = NR_init_module; break;
    case X64_finit_module: id = NR_finit_module; break;
    case X64_delete_module: id = NR_delete_module; break;
    case X64_kexec_load: id = NR_kexec_load; break;
    case X64_iopl: return lx_dispatch(c, mem, NR_iopl, a);
    case X64_ioperm: return lx_dispatch(c, mem, NR_ioperm, a);
    case X64_modify_ldt: return (uint32_t)lx_modify_ldt((uint32_t)a[0], a[1], (uint32_t)a[2]);
    case X64_uprobe: return -71;
    case X64_rt_tgsigqueueinfo: id = NR_rt_tgsigqueueinfo; break;
    case X64_pidfd_send_signal: id = NR_pidfd_send_signal; break;
    case X64_personality: id = NR_personality; break;
    case X64_restart_syscall: id = NR_restart_syscall; break;
    case X64_sched_setparam: id = NR_sched_setparam; break;
    case X64_sched_getparam: id = NR_sched_getparam; break;
    case X64_sched_setscheduler: id = NR_sched_setscheduler; break;
    case X64_sched_get_priority_max: id = NR_sched_get_priority_max; break;
    case X64_sched_get_priority_min: id = NR_sched_get_priority_min; break;
    case X64_sched_rr_get_interval: id = NR_sched_rr_get_interval; break;
    case X64_sched_setaffinity: id = NR_sched_setaffinity; break;
    case X64_getcpu: id = NR_getcpu; break;
    case X64_add_key: id = NR_add_key; break;
    case X64_request_key: id = NR_request_key; break;
    case X64_keyctl: id = NR_keyctl; break;
    case X64_sched_setattr: id = NR_sched_setattr; break;
    case X64_sched_getattr: id = NR_sched_getattr; break;
    default: break;
    }
    /* coverage:end */
    return lx_dispatch(c, mem, id, b);
}

enum { PR_GET_TSC_ = 25, PR_SET_TSC_ = 26 };

int64_t lx_arch_prctl(uint32_t option, const uint64_t a[6])
{
    lx_px *px = lx_px_of(lx_cur());
    switch (option) {
    case PR_GET_TSC_: return lx_put_u32(a[1], px->tsc ? px->tsc : 1) ? 0 : -L_EFAULT;
    case PR_SET_TSC_:
        if (a[1] != 1 && a[1] != 2)
            return -L_EINVAL;
        px->tsc = (uint8_t)a[1];
        return 0;
    default: return -L_EINVAL;
    }
}

uint64_t lx_arch_untag(uint64_t a) { return a; }

void lx_arch_untag_as(const lx_px *px) { (void)px; }

void lx_arch_untag_args(uint32_t nr, uint64_t a[6])
{
    (void)nr;
    (void)a;
}
