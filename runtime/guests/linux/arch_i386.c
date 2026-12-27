/**
 * @file arch_i386.c
 * @brief The Linux layer on i386: `int 0x80` and `sysenter` entry (number in
 * eax, arguments in ebx, ecx, edx, esi, edi, ebp), the i386 system call
 * numbers mapped to the layer's ids with the 32-bit layouts compat.h packs,
 * set_thread_area and the %gs base, the 32-bit signal frames (sigframe and
 * rt_sigframe), a 32-bit initial stack, and a 4 GiB guest address space.
 * Registers are reached only through x86.h (the CPU layer).
 */
#include "abi_i386.h"
#include "sys_proc.h"
#include "arch.h"
#include "gorder.h"
#include "lxmisc.h"
#include "compat.h"
#include "sys_fs.h"
#include "sys_keys.h"
#include "vdso_i386.h"
#include "x86.h"

#include <string.h>

const char lx_arch_name[] = "i386";
const unsigned lx_arch_word = 4;
const bool lx_arch_big = false;
const char lx_arch_platform[] = "i686";

enum {
    L_AT_SYSINFO = 32,
    FRAME_RT = 0,
    FRAME_OLD = 1,
    RT_INFO = 16,
    RT_UC = RT_INFO + L_SIGINFO_BYTES,
    RT_RETCODE = RT_UC + I386_UCONTEXT_BYTES,
    FRAME_FP = 272,
    FRAME_TOTAL = FRAME_FP + I386_FPSTATE_BYTES,
    OLD_SC = 8,
    OLD_EXTRAMASK = OLD_SC + I386_SIGCONTEXT_BYTES,
    OLD_RETCODE = OLD_EXTRAMASK + 4,
    MAX_NEST = 64
};

_Static_assert(RT_RETCODE + 8 <= FRAME_FP, "the rt frame fits before the fpstate");
_Static_assert(OLD_RETCODE + 8 <= FRAME_FP, "the old frame fits before the fpstate");

static _Thread_local bool via_sysenter;
static _Thread_local uint8_t frame_kind[MAX_NEST];
static _Thread_local unsigned frame_depth;

static const rl_guest_desc linux_guest = {
    .name = "linux",
    .page_size = L_PAGE,
    .address_bits = 32,
    .tick_hz = 1000000000,
};

static uint16_t tls_selector(unsigned n);

static uint64_t vdso(void) { return lx.prog ? lx.prog->vdso_base : 0; }

static rl_x86_regs get_regs(const rl_ctx *c)
{
    rl_x86_regs r;
    rl_x86_regs_get(c, &r);
    return r;
}

int lx_arch_core_init(void) { return rl_core_init(&linux_guest, rl_x86_cpu()); }

int lx_arch_vm_init(rl_vm *vm) { return rl_vm_init_size(vm, 1ull << 32, 0); }

/**
 * @brief The trap hook of lifted code (rl_x86_trap): `int 0x80` and
 * `sysenter` are system calls; any other trap is a fault the layer reports
 * and stops on, as it does for faults on aarch64.
 */
static int trap(rl_ctx *c, uint8_t *mem, uint32_t code)
{
    if (code == RL_X86_TRAP_INT80)
        return rl_int80(c, mem);
    if (code == RL_X86_TRAP_SYSENTER)
        return rl_sysenter(c, mem);
    return rl_guest_fatal(c, "trap", "trap 0x%x at guest pc 0x%08x is not a system call", code, c->pc);
}

void lx_arch_install_hooks(void)
{
    rl_x86_set_safepoint_hook(lx_safepoint);
    rl_x86_set_trap_hook(trap);
}

bool lx_arch_trampoline(void) { return rl_x86_trampoline(); }

uint32_t rl_x86_load_seg(rl_ctx *c, unsigned seg, uint16_t sel)
{
    uint32_t base = 0;
    bool known = sel == 0 || sel == 0x23 || sel == 0x2b;
    for (unsigned n = 0; n < I386_TLS_COUNT; n++)
        if (sel == tls_selector(n) && (c->tls_used & (1u << n)) != 0) {
            base = c->tls_base[n];
            known = true;
        }
    if (seg == 1 || !known) {
        rl_guest_fatal(c, "segment", "a load of segment %u with selector 0x%x faults (general protection)", seg, sel);
        return 0;
    }
    return seg == 4 || seg == 5 ? base : 0;
}

int lx_arch_call_guest(rl_ctx *c, uint8_t *mem, uint64_t entry) { return rl_x86_call_guest(c, mem, (uint32_t)entry); }

int lx_arch_start_guest(rl_ctx *c, uint8_t *mem, uint64_t entry) { return rl_x86_start_guest(c, mem, (uint32_t)entry); }

void lx_arch_sys_args(const rl_ctx *c, uint32_t *nr, uint64_t a[6])
{
    rl_x86_regs r = get_regs(c);
    *nr = r.eax;
    a[0] = r.ebx;
    a[1] = r.ecx;
    a[2] = r.edx;
    a[3] = r.esi;
    a[4] = r.edi;
    a[5] = r.ebp;
    if (via_sysenter) {
        uint32_t sixth = 0;
        if (!lx_get(&sixth, r.ebp, 4))
            sixth = 0;
        a[5] = sixth;
    }
}

void lx_arch_sys_result(rl_ctx *c, int64_t v)
{
    rl_x86_regs r = get_regs(c);
    r.eax = (uint32_t)v;
    if (via_sysenter)
        r.eip = (uint32_t)(vdso() + LX_I386_VDSO_SYSENTER_RETURN);
    rl_x86_regs_set(c, &r);
}

void lx_arch_sys_restart(rl_ctx *c, uint32_t nr, const uint64_t a[6])
{
    rl_x86_regs r = get_regs(c);
    r.eax = nr;
    r.ebx = (uint32_t)a[0];
    if (via_sysenter)
        r.eip = (uint32_t)(vdso() + LX_I386_VDSO_SYSENTER_RETURN);
    rl_x86_regs_set(c, &r);
}

void lx_arch_sys_begin(rl_ctx *c) { (void)c; }

bool lx_arch_traces_path(uint32_t nr) { return nr == I386_open || nr == I386_openat || nr == I386_access || nr == I386_stat64; }

uint64_t lx_arch_trap_bias(void) { return 0; }

int rl_int80(rl_ctx *c, uint8_t *mem)
{
    via_sysenter = false;
    return lx_syscall_entry(c, mem);
}

int rl_sysenter(rl_ctx *c, uint8_t *mem)
{
    via_sysenter = true;
    int rc = lx_syscall_entry(c, mem);
    via_sysenter = false;
    return rc;
}

uint64_t lx_arch_sp(const rl_ctx *c) { return get_regs(c).esp; }

void lx_arch_set_sp(rl_ctx *c, uint64_t sp)
{
    rl_x86_regs r = get_regs(c);
    r.esp = (uint32_t)sp;
    rl_x86_regs_set(c, &r);
}

uint64_t lx_arch_pc(const rl_ctx *c) { return get_regs(c).eip; }

void lx_arch_set_pc(rl_ctx *c, uint64_t pc)
{
    rl_x86_regs r = get_regs(c);
    r.eip = (uint32_t)pc;
    rl_x86_regs_set(c, &r);
}

uint64_t lx_arch_after_trap(const rl_ctx *c)
{
    if (via_sysenter)
        return vdso() + LX_I386_VDSO_SYSENTER_RETURN;
    return get_regs(c).eip;
}

size_t lx_arch_aux_extra(const rl_linux_program *p, uint64_t (*out)[2])
{
    size_t n = 0;
    out[n][0] = L_AT_HWCAP;
    out[n++][1] = p->hwcap;
    out[n][0] = L_AT_HWCAP2;
    out[n++][1] = 0;
    if (p->vdso_base) {
        out[n][0] = L_AT_SYSINFO;
        out[n++][1] = p->vdso_base + LX_I386_VDSO_VSYSCALL;
    }
    return n;
}

int lx_arch_map_extra(void)
{
    uint64_t base = vdso();
    if (!base)
        return 0;
    for (uint32_t i = 0; i < lx.prog->module_count; i++)
        if (lx.prog->modules[i].role == RL_LINUX_VDSO)
            return 0;
    if (lx_map(base, L_PAGE, L_PROT_READ | L_PROT_WRITE) != 0)
        return -1;
    rl_vm_kernel_write(&lx.vm, base, lx_i386_vdso_code(), LX_I386_VDSO_BYTES);
    return rl_vm_set(&lx.vm, base, L_PAGE, RL_VM_RX, 1, RL_VM_KEEP);
}

uint64_t lx_arch_space_top(const rl_vm *vm) { return vm->size; }

uint64_t lx_arch_frame_bytes(void) { return FRAME_TOTAL; }

uint64_t lx_arch_frame_place(uint64_t sp)
{
    uint64_t x = sp - FRAME_TOTAL;
    return ((x + 4) & ~15ull) - 4;
}

static uint32_t rd32(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static void wr32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }

/** @brief The user selector of TLS descriptor n. */
static uint16_t tls_selector(unsigned n) { return (uint16_t)(((I386_TLS_MIN + n) << 3) | 3); }

/** @brief The base %gs addresses with after the selector sel is loaded: the TLS descriptor it names, else 0. */
static uint32_t base_for_gs(const rl_x86_regs *r, uint16_t sel)
{
    for (unsigned n = 0; n < I386_TLS_COUNT; n++)
        if (sel == tls_selector(n) && (r->tls_used & (1u << n)))
            return r->tls_base[n];
    return 0;
}

/** @brief Fills a struct _fpstate_32 (the fsave-format head, then the FXSAVE image) from the FXSAVE image fx. */
static void pack_fpstate(uint8_t *o, const uint8_t fx[512])
{
    memset(o, 0, I386_FPSTATE_BYTES);
    uint16_t fcw, fsw;
    memcpy(&fcw, fx, 2);
    memcpy(&fsw, fx + 2, 2);
    wr32(o + 0, fcw);
    wr32(o + 4, fsw);
    wr32(o + 8, 0xffffffffu);
    wr32(o + 12, rd32(fx + 8));
    wr32(o + 16, rd32(fx + 12));
    wr32(o + 20, rd32(fx + 16));
    wr32(o + 24, rd32(fx + 20));
    for (int i = 0; i < 8; i++)
        memcpy(o + 28 + 10 * i, fx + 32 + 16 * i, 10);
    uint16_t status = fsw, magic = 0;
    memcpy(o + 108, &status, 2);
    memcpy(o + I386_FPSTATE_MAGIC_OFFSET, &magic, 2);
    memcpy(o + 112, fx, 512);
}

int lx_arch_frame_build(rl_ctx *c, uint8_t *mem, uint64_t frame, int sig, const lx_pending_sig *p, const lx_sigaction *act, uint64_t resume)
{
    bool rt = (act->flags & L_SA_SIGINFO) != 0;
    uint64_t ret;
    if (act->flags & L_SA_RESTORER) {
        ret = act->restorer;
    } else if (vdso()) {
        ret = vdso() + (rt ? LX_I386_VDSO_RT_SIGRETURN : LX_I386_VDSO_SIGRETURN);
    } else {
        return -1;
    }
    rl_x86_regs r = get_regs(c);
    uint8_t fx[512];
    rl_x86_fx_get(c, fx);
    uint8_t *f = mem + frame;
    memset(f, 0, FRAME_TOTAL);
    uint64_t fp = frame + FRAME_FP;
    pack_fpstate(f + FRAME_FP, fx);
    uint64_t sc_off = rt ? RT_UC + I386_UC_MCONTEXT : OLD_SC;
    uint8_t *sc = f + sc_off;
    wr32(sc + I386_SC_GS, r.gs);
    wr32(sc + I386_SC_FS, r.fs);
    wr32(sc + I386_SC_ES, r.es);
    wr32(sc + I386_SC_DS, r.ds);
    wr32(sc + I386_SC_EDI, r.edi);
    wr32(sc + I386_SC_ESI, r.esi);
    wr32(sc + I386_SC_EBP, r.ebp);
    wr32(sc + I386_SC_ESP, r.esp);
    wr32(sc + I386_SC_EBX, r.ebx);
    wr32(sc + I386_SC_EDX, r.edx);
    wr32(sc + I386_SC_ECX, r.ecx);
    wr32(sc + I386_SC_EAX, r.eax);
    wr32(sc + I386_SC_EIP, (uint32_t)resume);
    wr32(sc + I386_SC_CS, r.cs);
    wr32(sc + I386_SC_EFLAGS, r.eflags);
    wr32(sc + I386_SC_ESP_AT_SIGNAL, r.esp);
    wr32(sc + I386_SC_SS, r.ss);
    wr32(sc + I386_SC_FPSTATE, (uint32_t)fp);
    wr32(sc + I386_SC_OLDMASK, (uint32_t)lx_cur()->blocked);
    wr32(f + 0, (uint32_t)ret);
    wr32(f + 4, (uint32_t)sig);
    if (rt) {
        wr32(f + 8, (uint32_t)(frame + RT_INFO));
        wr32(f + 12, (uint32_t)(frame + RT_UC));
        uint8_t *info = f + RT_INFO;
        lx_pending_siginfo(p, sig, info);
        uint8_t *uc = f + RT_UC;
        int32_t ss_flags = lx_cur()->on_altstack ? L_SS_ONSTACK : (lx_cur()->altstack_size ? 0 : L_SS_DISABLE);
        wr32(uc + I386_UC_STACK, (uint32_t)lx_cur()->altstack_sp);
        wr32(uc + I386_UC_STACK + 4, (uint32_t)ss_flags);
        wr32(uc + I386_UC_STACK + 8, (uint32_t)lx_cur()->altstack_size);
        memcpy(uc + I386_UC_SIGMASK, &lx_cur()->blocked, 8);
        static const uint8_t code[8] = { 0xb8, 0xad, 0, 0, 0, 0xcd, 0x80, 0 };
        memcpy(f + RT_RETCODE, code, 8);
    } else {
        wr32(f + OLD_EXTRAMASK, (uint32_t)(lx_cur()->blocked >> 32));
        static const uint8_t code[8] = { 0x58, 0xb8, 0x77, 0, 0, 0, 0xcd, 0x80 };
        memcpy(f + OLD_RETCODE, code, 8);
    }
    if (frame_depth < MAX_NEST)
        frame_kind[frame_depth] = rt ? FRAME_RT : FRAME_OLD;
    frame_depth++;
    r.esp = (uint32_t)frame;
    r.eax = (uint32_t)sig;
    r.edx = rt ? (uint32_t)(frame + RT_INFO) : 0;
    r.ecx = rt ? (uint32_t)(frame + RT_UC) : 0;
    r.eflags &= ~(0x100u | 0x400u | 0x40000u);
    rl_x86_regs_set(c, &r);
    return 0;
}

uint64_t lx_arch_frame_restore(rl_ctx *c, uint8_t *mem, uint64_t frame, uint64_t *mask)
{
    unsigned depth = frame_depth ? --frame_depth : 0;
    bool rt = depth < MAX_NEST && frame_kind[depth] == FRAME_RT;
    const uint8_t *f = mem + frame;
    const uint8_t *sc = f + (rt ? RT_UC + I386_UC_MCONTEXT : OLD_SC);
    rl_x86_regs r = get_regs(c);
    r.gs = (uint16_t)rd32(sc + I386_SC_GS);
    r.fs = (uint16_t)rd32(sc + I386_SC_FS);
    r.es = (uint16_t)rd32(sc + I386_SC_ES);
    r.ds = (uint16_t)rd32(sc + I386_SC_DS);
    r.edi = rd32(sc + I386_SC_EDI);
    r.esi = rd32(sc + I386_SC_ESI);
    r.ebp = rd32(sc + I386_SC_EBP);
    r.esp = rd32(sc + I386_SC_ESP);
    r.ebx = rd32(sc + I386_SC_EBX);
    r.edx = rd32(sc + I386_SC_EDX);
    r.ecx = rd32(sc + I386_SC_ECX);
    r.eax = rd32(sc + I386_SC_EAX);
    uint32_t eip = rd32(sc + I386_SC_EIP);
    r.eflags = (r.eflags & ~I386_EFLAGS_USER) | (rd32(sc + I386_SC_EFLAGS) & I386_EFLAGS_USER);
    r.gs_base = base_for_gs(&r, r.gs);
    r.fs_base = base_for_gs(&r, r.fs);
    uint32_t fp = rd32(sc + I386_SC_FPSTATE);
    if (fp) {
        uint8_t fx[512];
        if (lx_get(fx, (uint64_t)fp + 112, 512))
            rl_x86_fx_set(c, fx);
    }
    r.eip = eip;
    rl_x86_regs_set(c, &r);
    if (rt) {
        memcpy(mask, f + RT_UC + I386_UC_SIGMASK, 8);
    } else {
        *mask = (uint64_t)rd32(sc + I386_SC_OLDMASK) | ((uint64_t)rd32(f + OLD_EXTRAMASK) << 32);
    }
    return eip;
}

void lx_arch_redirect(rl_ctx *c, uint64_t resume_from) { lx_arch_set_pc(c, resume_from); }

/** @brief struct user_desc: entry_number, base_addr, limit, flags. */
typedef struct user_desc {
    int32_t entry;
    uint32_t base;
    uint32_t limit;
    uint32_t flags;
} user_desc;

/** @brief Installs the descriptor at addr in r; writes the entry number back when the guest asked for any (-1). 0 or -errno. */
static int64_t install_tls(rl_x86_regs *r, uint64_t addr)
{
    user_desc d;
    if (!lx_get(&d, addr, sizeof d))
        return -L_EFAULT;
    int n;
    if (d.entry == -1) {
        for (n = 0; n < I386_TLS_COUNT && (r->tls_used & (1u << n)); n++)
            ;
        if (n == I386_TLS_COUNT)
            return -L_ESRCH;
    } else {
        if (d.entry < I386_TLS_MIN || d.entry >= I386_TLS_MIN + I386_TLS_COUNT)
            return -L_EINVAL;
        n = d.entry - I386_TLS_MIN;
    }
    r->tls_base[n] = d.base;
    r->tls_used |= (uint8_t)(1u << n);
    if (d.entry == -1) {
        int32_t e = I386_TLS_MIN + n;
        if (!lx_put(addr, &e, 4))
            return -L_EFAULT;
    }
    if (r->gs == tls_selector((unsigned)n))
        r->gs_base = d.base;
    return 0;
}

static int64_t sys_set_thread_area(rl_ctx *c, uint64_t addr)
{
    rl_x86_regs r = get_regs(c);
    int64_t rc = install_tls(&r, addr);
    if (rc == 0)
        rl_x86_regs_set(c, &r);
    return rc;
}

static int64_t sys_get_thread_area(rl_ctx *c, uint64_t addr)
{
    user_desc d;
    if (!lx_get(&d, addr, sizeof d))
        return -L_EFAULT;
    if (d.entry < I386_TLS_MIN || d.entry >= I386_TLS_MIN + I386_TLS_COUNT)
        return -L_EINVAL;
    rl_x86_regs r = get_regs(c);
    unsigned n = (unsigned)(d.entry - I386_TLS_MIN);
    memset(&d.base, 0, 12);
    d.base = r.tls_base[n];
    d.limit = 0xfffff;
    d.flags = (r.tls_used & (1u << n)) ? 0x51u : 0;
    return lx_put(addr, &d, sizeof d) ? 0 : -L_EFAULT;
}

int lx_arch_clone_regs(rl_ctx *n, const rl_ctx *c, uint64_t flags, const uint64_t a[6])
{
    rl_x86_regs r = get_regs(c);
    if (flags & L_CLONE_SETTLS) {
        int64_t rc = install_tls(&r, a[3]);
        if (rc < 0)
            return (int)rc;
    }
    uint8_t fx[512];
    rl_x86_fx_get(c, fx);
    rl_x86_fx_set(n, fx);
    r.eax = 0;
    if (a[1])
        r.esp = (uint32_t)a[1];
    r.eip = (uint32_t)lx_arch_after_trap(c);
    rl_x86_regs_set(n, &r);
    return 0;
}

unsigned lx_arch_clone_ctid_arg(void) { return 4; }

/* no GDB register set for x86 yet: the server stays off for i386 programs */
const struct rl_gdb_cpu *lx_arch_gdb(void) { return NULL; }

int lx_arch_fork_regs(rl_ctx *c, uint64_t flags, const uint64_t a[6])
{
    rl_x86_regs r = get_regs(c);
    if (flags & L_CLONE_SETTLS) {
        int64_t rc = install_tls(&r, a[3]);
        if (rc < 0)
            return (int)rc;
    }
    if (a[1])
        r.esp = (uint32_t)a[1];
    rl_x86_regs_set(c, &r);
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
    rl_x86_regs r;
    memset(&r, 0, sizeof r);
    r.esp = (uint32_t)sp;
    r.eip = (uint32_t)entry;
    r.eflags = 0x202;
    r.cs = 0x23;
    r.ss = r.ds = r.es = 0x2b;
    rl_x86_regs_set(c, &r);
}

static uint32_t open_flags(uint32_t f)
{
    uint32_t o = f & ~(uint32_t)(I386_O_DIRECT | I386_O_LARGEFILE | I386_O_DIRECTORY | I386_O_NOFOLLOW);
    if (f & I386_O_DIRECT)
        o |= L_O_DIRECT;
    if (f & I386_O_LARGEFILE)
        o |= L_O_LARGEFILE;
    if (f & I386_O_DIRECTORY)
        o |= L_O_DIRECTORY;
    if (f & I386_O_NOFOLLOW)
        o |= L_O_NOFOLLOW;
    return o;
}

static uint32_t open_flags_back(uint32_t f)
{
    uint32_t o = f & ~(uint32_t)(L_O_DIRECT | L_O_LARGEFILE | L_O_DIRECTORY | L_O_NOFOLLOW);
    if (f & L_O_DIRECT)
        o |= I386_O_DIRECT;
    if (f & L_O_LARGEFILE)
        o |= I386_O_LARGEFILE;
    if (f & L_O_DIRECTORY)
        o |= I386_O_DIRECTORY;
    if (f & L_O_NOFOLLOW)
        o |= I386_O_NOFOLLOW;
    return o;
}

static uint64_t sx(uint64_t v) { return (uint64_t)(int64_t)(int32_t)v; }

/** @brief A 16-bit user or group id widened as the kernel's low2highuid does: 0xffff stays "no change". */
static uint64_t uid16(uint64_t v) { return (uint16_t)v == 0xffff ? (uint64_t)(uint32_t)-1 : (uint16_t)v; }

/** @brief Words socketcall(2) reads from its argument block for each call, indexed by the call number (0 when unsupported). */
static const uint8_t socketcall_args[] = {
    [I386_SYS_SOCKET] = 3,      [I386_SYS_BIND] = 3,        [I386_SYS_CONNECT] = 3,   [I386_SYS_LISTEN] = 2,
    [I386_SYS_ACCEPT] = 3,      [I386_SYS_GETSOCKNAME] = 3, [I386_SYS_GETPEERNAME] = 3, [I386_SYS_SOCKETPAIR] = 4,
    [I386_SYS_SEND] = 4,        [I386_SYS_RECV] = 4,        [I386_SYS_SENDTO] = 6,    [I386_SYS_RECVFROM] = 6,
    [I386_SYS_SHUTDOWN] = 2,    [I386_SYS_SETSOCKOPT] = 5,  [I386_SYS_GETSOCKOPT] = 5, [I386_SYS_SENDMSG] = 3,
    [I386_SYS_RECVMSG] = 3,     [I386_SYS_ACCEPT4] = 4,     [I386_SYS_RECVMMSG] = 5,  [I386_SYS_SENDMMSG] = 4,
};

/** @brief socketcall(2): the call's 32-bit argument words are read from the guest block at args and passed to the call's own handler. */
static int64_t sys_socketcall(rl_ctx *c, uint8_t *mem, uint64_t call, uint64_t args)
{
    if (call >= sizeof socketcall_args || !socketcall_args[call])
        return -L_EINVAL;
    uint32_t w[6] = { 0 };
    if (!lx_get(w, args, 4u * socketcall_args[call]))
        return -L_EFAULT;
    uint64_t b[6] = { 0 };
    for (unsigned i = 0; i < socketcall_args[call]; i++)
        b[i] = w[i];
    uint32_t id;
    switch (call) {
    case I386_SYS_SOCKET: id = NR_socket; break;
    case I386_SYS_BIND: id = NR_bind; break;
    case I386_SYS_CONNECT: id = NR_connect; break;
    case I386_SYS_LISTEN: id = NR_listen; break;
    case I386_SYS_ACCEPT: id = NR_accept; break;
    case I386_SYS_GETSOCKNAME: id = NR_getsockname; break;
    case I386_SYS_GETPEERNAME: id = NR_getpeername; break;
    case I386_SYS_SOCKETPAIR: id = NR_socketpair; break;
    case I386_SYS_SEND:
    case I386_SYS_SENDTO: id = NR_sendto; break;
    case I386_SYS_RECV:
    case I386_SYS_RECVFROM: id = NR_recvfrom; break;
    case I386_SYS_SHUTDOWN: id = NR_shutdown; break;
    case I386_SYS_SETSOCKOPT: id = NR_setsockopt; break;
    case I386_SYS_GETSOCKOPT: id = NR_getsockopt; break;
    case I386_SYS_SENDMSG: id = NR_sendmsg; break;
    case I386_SYS_RECVMSG: id = NR_recvmsg; break;
    case I386_SYS_RECVMMSG:
        lx_ts32 = true;
        id = NR_recvmmsg;
        break;
    case I386_SYS_SENDMMSG: id = NR_sendmmsg; break;
    default: id = NR_accept4; break;
    }
    return lx_dispatch(c, mem, id, b);
}

/** @brief openat2 with open_how's flags in the x86 values and a 32-bit directory descriptor. */
static int64_t openat2_x86(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    uint64_t b[6] = { sx(a[0]), a[1], a[2], a[3], 0, 0 };
    return lx_openat2(c, mem, b, open_flags);
}

enum { I386_ARCH_GET_CPUID = 0x1011, I386_ARCH_SET_CPUID = 0x1012 };

/** @brief arch_prctl of a 32-bit program: the CPUID-faulting query and setting; the segment-base codes are the 64-bit ABI's (EINVAL). */
static int64_t i386_arch_prctl(uint64_t code, uint64_t arg)
{
    switch ((uint32_t)code) {
    case I386_ARCH_GET_CPUID: return 1;
    case I386_ARCH_SET_CPUID: return (uint32_t)arg == 1 ? 0 : -L_ENODEV;
    default: return -L_EINVAL;
    }
}

int64_t lx_arch_syscall(rl_ctx *c, uint8_t *mem, uint32_t nr, const uint64_t a[6])
{
    uint64_t b[6];
    memcpy(b, a, sizeof b);
    uint32_t id = NR_unmapped | nr;
    const uint64_t cwd = (uint64_t)(int64_t)L_AT_FDCWD;
    /* coverage:region linux/syscalls-i386 via=linux/syscalls-arm64@id */
    switch (nr) {
    case I386_exit: id = NR_exit; break;
    case I386_exit_group: id = NR_exit_group; break;
    case I386_read: id = NR_read; break;
    case I386_write: id = NR_write; break;
    case I386_close: id = NR_close; break;
    case I386_open:
        id = NR_openat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = open_flags((uint32_t)a[1]);
        b[3] = a[2];
        break;
    case I386_openat:
        id = NR_openat;
        b[0] = sx(a[0]);
        b[2] = open_flags((uint32_t)a[2]);
        break;
    case I386_lseek:
        id = NR_lseek;
        b[1] = sx(a[1]);
        break;
    case I386_llseek: {
        b[1] = (a[1] << 32) | (a[2] & 0xffffffffu);
        b[2] = a[4];
        int64_t r = lx_dispatch(c, mem, NR_lseek, b);
        if (r < 0)
            return r;
        return lx_put(a[3], &r, 8) ? 0 : -L_EFAULT;
    }
    case I386_pread64:
    case I386_pwrite64:
        id = nr == I386_pread64 ? NR_pread64 : NR_pwrite64;
        b[3] = (a[4] << 32) | (a[3] & 0xffffffffu);
        break;
    case I386_ftruncate64:
        id = NR_ftruncate;
        b[1] = (a[2] << 32) | (a[1] & 0xffffffffu);
        break;
    case I386_readv: id = NR_readv; break;
    case I386_writev: id = NR_writev; break;
    case I386_stat64:
    case I386_lstat64:
        id = NR_newfstatat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = a[1];
        b[3] = nr == I386_lstat64 ? L_AT_SYMLINK_NOFOLLOW : 0;
        break;
    case I386_fstat64: id = NR_fstat; break;
    case I386_fstatat64:
        id = NR_newfstatat;
        b[0] = sx(a[0]);
        break;
    case I386_statx:
        id = NR_statx;
        b[0] = sx(a[0]);
        break;
    case I386_access:
        id = NR_faccessat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = a[1];
        b[3] = 0;
        break;
    case I386_faccessat:
        id = NR_faccessat;
        b[0] = sx(a[0]);
        b[3] = 0;
        break;
    case I386_mkdir:
        id = NR_mkdirat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = a[1];
        break;
    case I386_mkdirat:
        id = NR_mkdirat;
        b[0] = sx(a[0]);
        break;
    case I386_unlink:
    case I386_rmdir:
        id = NR_unlinkat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = nr == I386_rmdir ? L_AT_REMOVEDIR : 0;
        break;
    case I386_unlinkat:
        id = NR_unlinkat;
        b[0] = sx(a[0]);
        break;
    case I386_rename:
        id = NR_renameat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = cwd;
        b[3] = a[1];
        break;
    case I386_renameat:
        id = NR_renameat;
        b[0] = sx(a[0]);
        b[2] = sx(a[2]);
        break;
    case I386_readlink:
        id = NR_readlinkat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = a[1];
        b[3] = a[2];
        break;
    case I386_readlinkat:
        id = NR_readlinkat;
        b[0] = sx(a[0]);
        break;
    case I386_chmod:
        id = NR_fchmodat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = a[1];
        b[3] = 0;
        break;
    case I386_fchmodat:
        id = NR_fchmodat;
        b[0] = sx(a[0]);
        b[3] = 0;
        break;
    case I386_chdir: id = NR_chdir; break;
    case I386_getcwd: id = NR_getcwd; break;
    case I386_dup: id = NR_dup; break;
    case I386_dup2:
        if (a[0] == a[1])
            return lx_dispatch(c, mem, NR_fcntl, (uint64_t[6]){ a[0], L_F_GETFD, 0, 0, 0, 0 }) < 0 ? -L_EBADF : (int64_t)a[1];
        id = NR_dup3;
        b[2] = 0;
        break;
    case I386_dup3: id = NR_dup3; break;
    case I386_pipe:
        id = NR_pipe2;
        b[1] = 0;
        break;
    case I386_pipe2: id = NR_pipe2; break;
    case I386_ioctl: id = NR_ioctl; break;
    case I386_umask: id = NR_umask; break;
    case I386_fsync: id = NR_fsync; break;
    case I386_fdatasync: id = NR_fdatasync; break;
    case I386_getdents64: id = NR_getdents64; break;
    case I386_fcntl:
    case I386_fcntl64: {
        id = NR_fcntl;
        if (a[1] == L_F_SETFL)
            b[2] = open_flags((uint32_t)a[2]);
        int64_t r = lx_dispatch(c, mem, id, b);
        return a[1] == L_F_GETFL && r >= 0 ? (int64_t)open_flags_back((uint32_t)r) : r;
    }
    case I386_poll: id = NR_poll_ms; break;
    case I386_ppoll:
        lx_ts32 = true;
        id = NR_ppoll;
        break;
    case I386_ppoll_time64: id = NR_ppoll; break;
    case I386_pselect6:
        lx_ts32 = true;
        id = NR_pselect6;
        break;
    case I386_pselect6_time64: id = NR_pselect6; break;
    case I386_getitimer: id = NR_getitimer; break;
    case I386_setitimer: id = NR_setitimer; break;
    case I386_brk: id = NR_brk; break;
    case I386_munmap: id = NR_munmap; break;
    case I386_mprotect: id = NR_mprotect; break;
    case I386_mremap: id = NR_mremap; break;
    case I386_madvise: id = NR_madvise; break;
    case I386_sendmmsg: id = NR_sendmmsg; break;
    case I386_recvmmsg:
        lx_ts32 = true;
        id = NR_recvmmsg;
        break;
    case I386_recvmmsg_time64: id = NR_recvmmsg; break;
    case I386_time: id = NR_lx_time; break;
    case I386_stime: id = NR_lx_stime; break;
    case I386_alarm: id = NR_lx_alarm; break;
    case I386_utime: id = NR_lx_utime; break;
    case I386_utimes: id = NR_lx_utimes; break;
    case I386_futimesat: id = NR_lx_futimesat; break;
    case I386_settimeofday: id = NR_settimeofday; break;
    case I386_adjtimex:
        lx_ts32 = true;
        id = NR_adjtimex;
        break;
    case I386_clock_adjtime:
        lx_ts32 = true;
        id = NR_clock_adjtime;
        break;
    case I386_clock_adjtime64: id = NR_clock_adjtime; break;
    case I386_clock_settime:
        lx_ts32 = true;
        id = NR_clock_settime;
        break;
    case I386_clock_settime64: id = NR_clock_settime; break;
    case I386_timer_create: id = NR_timer_create; break;
    case I386_timer_settime:
        lx_ts32 = true;
        id = NR_timer_settime;
        break;
    case I386_timer_settime64: id = NR_timer_settime; break;
    case I386_timer_gettime:
        lx_ts32 = true;
        id = NR_timer_gettime;
        break;
    case I386_timer_gettime64: id = NR_timer_gettime; break;
    case I386_timer_getoverrun: id = NR_timer_getoverrun; break;
    case I386_timer_delete: id = NR_timer_delete; break;
    case I386_msync: id = NR_msync; break;
    case I386_mincore: id = NR_mincore; break;
    case I386_mlock: id = NR_mlock; break;
    case I386_munlock: id = NR_munlock; break;
    case I386_mlockall: id = NR_mlockall; break;
    case I386_munlockall: id = NR_munlockall; break;
    case I386_remap_file_pages: id = NR_remap_file_pages; break;
    case I386_mbind: id = NR_mbind; break;
    case I386_ipc: return lx_i386_ipc(c, mem, a);
    case I386_semget: id = NR_semget; break;
    case I386_semctl: id = NR_semctl; break;
    case I386_shmget: id = NR_shmget; break;
    case I386_shmctl: id = NR_shmctl; break;
    case I386_shmat: id = NR_shmat; break;
    case I386_shmdt: id = NR_shmdt; break;
    case I386_msgget: id = NR_msgget; break;
    case I386_msgsnd: id = NR_msgsnd; break;
    case I386_msgrcv: id = NR_msgrcv; break;
    case I386_msgctl: id = NR_msgctl; break;
    case I386_mq_open: id = NR_mq_open; break;
    case I386_mq_unlink: id = NR_mq_unlink; break;
    case I386_mq_notify: id = NR_mq_notify; break;
    case I386_mq_getsetattr: id = NR_mq_getsetattr; break;
    case I386_mq_timedsend:
        lx_ts32 = true;
        id = NR_mq_timedsend;
        break;
    case I386_mq_timedreceive:
        lx_ts32 = true;
        id = NR_mq_timedreceive;
        break;
    case I386_mq_timedsend_time64: id = NR_mq_timedsend; break;
    case I386_mq_timedreceive_time64: id = NR_mq_timedreceive; break;
    case I386_semtimedop_time64: id = NR_semtimedop; break;
    case I386_set_mempolicy: id = NR_set_mempolicy; break;
    case I386_get_mempolicy: id = NR_get_mempolicy; break;
    case I386_migrate_pages: id = NR_migrate_pages; break;
    case I386_move_pages: id = NR_move_pages; break;
    case I386_membarrier: id = NR_membarrier; break;
    case I386_mlock2: id = NR_mlock2; break;
    case I386_pkey_mprotect: id = NR_pkey_mprotect; break;
    case I386_pkey_alloc: id = NR_pkey_alloc; break;
    case I386_pkey_free: id = NR_pkey_free; break;
    case I386_process_madvise: id = NR_process_madvise; break;
    case I386_process_mrelease: id = NR_process_mrelease; break;
    case I386_set_mempolicy_home_node: id = NR_set_mempolicy_home_node; break;
    case I386_cachestat: id = NR_cachestat; break;
    case I386_map_shadow_stack: id = NR_map_shadow_stack; break;
    case I386_readahead:
        id = NR_readahead;
        b[1] = (a[2] << 32) | (a[1] & 0xffffffffu);
        b[2] = a[3];
        break;
    case I386_fadvise64:
        id = NR_fadvise64;
        b[1] = (a[2] << 32) | (a[1] & 0xffffffffu);
        b[2] = a[3];
        b[3] = a[4];
        break;
    case I386_fadvise64_64:
        id = NR_fadvise64;
        b[1] = (a[2] << 32) | (a[1] & 0xffffffffu);
        b[2] = (a[4] << 32) | (a[3] & 0xffffffffu);
        b[3] = a[5];
        break;
    case I386_mmap2:
        id = NR_mmap;
        b[5] = a[5] << 12;
        break;
    case I386_old_mmap: {
        uint32_t w[6];
        if (!lx_get(w, a[0], sizeof w))
            return -L_EFAULT;
        for (int i = 0; i < 6; i++)
            b[i] = w[i];
        id = NR_mmap;
        break;
    }
    case I386_clone: id = NR_clone; break;
    case I386_fork:
        id = NR_clone;
        b[0] = L_SIGCHLD;
        b[1] = 0;
        break;
    case I386_vfork:
        id = NR_clone;
        b[0] = L_CLONE_VM | L_CLONE_VFORK | L_SIGCHLD;
        b[1] = 0;
        break;
    case I386_execve: id = NR_execve; break;
    case I386_execveat: id = NR_execveat; break;
    case I386_pause:
        id = NR_ppoll;
        b[0] = b[1] = b[2] = b[3] = 0;
        b[4] = 8;
        break;
    case I386_waitpid:
        id = NR_wait4;
        b[3] = 0;
        break;
    case I386_socketcall: return sys_socketcall(c, mem, a[0], a[1]);
    case I386_socket: id = NR_socket; break;
    case I386_socketpair: id = NR_socketpair; break;
    case I386_bind: id = NR_bind; break;
    case I386_connect: id = NR_connect; break;
    case I386_listen: id = NR_listen; break;
    case I386_accept4: id = NR_accept4; break;
    case I386_getsockopt: id = NR_getsockopt; break;
    case I386_setsockopt: id = NR_setsockopt; break;
    case I386_getsockname: id = NR_getsockname; break;
    case I386_getpeername: id = NR_getpeername; break;
    case I386_sendto: id = NR_sendto; break;
    case I386_sendmsg: id = NR_sendmsg; break;
    case I386_recvfrom: id = NR_recvfrom; break;
    case I386_recvmsg: id = NR_recvmsg; break;
    case I386_shutdown: id = NR_shutdown; break;
    case I386_clone3: id = NR_clone3; break;
    case I386_rseq: id = NR_rseq; break;
    case I386_sigreturn:
    case I386_rt_sigreturn: id = NR_rt_sigreturn; break;
    case I386_rt_sigaction: id = NR_rt_sigaction; break;
    case I386_rt_sigprocmask: id = NR_rt_sigprocmask; break;
    case I386_rt_sigpending: id = NR_rt_sigpending; break;
    case I386_rt_sigsuspend: id = NR_rt_sigsuspend; break;
    case I386_rt_sigtimedwait:
        lx_ts32 = true;
        id = NR_rt_sigtimedwait;
        break;
    case I386_rt_sigtimedwait_time64: id = NR_rt_sigtimedwait; break;
    case I386_sigaltstack: id = NR_sigaltstack; break;
    case I386_kill: id = NR_kill; break;
    case I386_tkill: id = NR_tkill; break;
    case I386_tgkill: id = NR_tgkill; break;
    case I386_getpid: id = NR_getpid; break;
    case I386_getppid: id = NR_getppid; break;
    case I386_gettid: id = NR_gettid; break;
    case I386_getuid:
    case I386_geteuid:
    case I386_getgid:
    case I386_getegid:
    case I386_setuid:
    case I386_setgid:
    case I386_setreuid:
    case I386_setregid:
    case I386_setresuid:
    case I386_getresuid:
    case I386_setresgid:
    case I386_getresgid:
    case I386_getgroups:
    case I386_setgroups: return lx_i386_id16(c, mem, nr, a);
    case I386_getuid32: id = NR_getuid; break;
    case I386_geteuid32: id = NR_geteuid; break;
    case I386_getgid32: id = NR_getgid; break;
    case I386_getegid32: id = NR_getegid; break;
    case I386_setuid32: id = NR_setuid; break;
    case I386_setgid32: id = NR_setgid; break;
    case I386_setreuid32: id = NR_setreuid; break;
    case I386_setregid32: id = NR_setregid; break;
    case I386_setresuid32: id = NR_setresuid; break;
    case I386_getresuid32: id = NR_getresuid; break;
    case I386_setresgid32: id = NR_setresgid; break;
    case I386_getresgid32: id = NR_getresgid; break;
    case I386_getgroups32: id = NR_getgroups; break;
    case I386_setgroups32: id = NR_setgroups; break;
    case I386_capget: id = NR_capget; break;
    case I386_capset: id = NR_capset; break;
    case I386_setpgid: id = NR_setpgid; break;
    case I386_getpgrp:
        id = NR_getpgid;
        b[0] = 0;
        break;
    case I386_setsid: id = NR_setsid; break;
    case I386_getpgid: id = NR_getpgid; break;
    case I386_getsid: id = NR_getsid; break;
    case I386_getpriority: id = NR_getpriority; break;
    case I386_setpriority: id = NR_setpriority; break;
    case I386_nice: id = NR_nice; break;
    case I386_waitid: id = NR_waitid; break;
    case I386_rt_sigqueueinfo: id = NR_rt_sigqueueinfo; break;
    case I386_flock: id = NR_flock; break;
    case I386_mseal: id = NR_mseal; break;
    case I386_arch_prctl: return i386_arch_prctl(a[0], a[1]);
    case I386_unshare: id = NR_unshare; break;
    case I386_setns: id = NR_setns; break;
    case I386_kcmp: id = NR_kcmp; break;
    case I386_bpf: id = NR_bpf; break;
    case I386_sethostname: id = NR_sethostname; break;
    case I386_setdomainname: id = NR_setdomainname; break;
    case I386_vhangup: id = NR_vhangup; break;
    case I386_acct: id = NR_acct; break;
    case I386_reboot: id = NR_reboot; break;
    case I386_syslog: id = NR_syslog; break;
    case I386_init_module: id = NR_init_module; break;
    case I386_finit_module: id = NR_finit_module; break;
    case I386_delete_module: id = NR_delete_module; break;
    case I386_kexec_load: id = NR_kexec_load; break;
    case I386_iopl: return lx_dispatch(c, mem, NR_iopl, a);
    case I386_ioperm: return lx_dispatch(c, mem, NR_ioperm, a);
    case I386_modify_ldt: return lx_modify_ldt((uint32_t)a[0], a[1], (uint32_t)a[2]);
    case I386_olduname: return lx_i386_olduname((uint32_t)a[0], false);
    case I386_oldolduname: return lx_i386_olduname((uint32_t)a[0], true);
    case I386_rt_tgsigqueueinfo: id = NR_rt_tgsigqueueinfo; break;
    case I386_pidfd_send_signal: id = NR_pidfd_send_signal; break;
    case I386_signal:
    case I386_sigaction:
    case I386_sgetmask:
    case I386_ssetmask:
    case I386_sigsuspend:
    case I386_sigpending:
    case I386_sigprocmask: return lx_i386_sig(c, mem, nr, a);
    case I386_personality: id = NR_personality; break;
    case I386_restart_syscall: id = NR_restart_syscall; break;
    case I386_sched_setparam: id = NR_sched_setparam; break;
    case I386_sched_getparam: id = NR_sched_getparam; break;
    case I386_sched_setscheduler: id = NR_sched_setscheduler; break;
    case I386_sched_getscheduler: id = NR_sched_getscheduler; break;
    case I386_sched_get_priority_max: id = NR_sched_get_priority_max; break;
    case I386_sched_get_priority_min: id = NR_sched_get_priority_min; break;
    case I386_sched_rr_get_interval:
        lx_ts32 = true;
        id = NR_sched_rr_get_interval;
        break;
    case I386_sched_rr_get_interval_time64: id = NR_sched_rr_get_interval; break;
    case I386_sched_setaffinity: id = NR_sched_setaffinity; break;
    case I386_getcpu: id = NR_getcpu; break;
    case I386_add_key: id = NR_add_key; break;
    case I386_request_key: id = NR_request_key; break;
    case I386_keyctl: id = NR_keyctl; break;
    case I386_sched_setattr: id = NR_sched_setattr; break;
    case I386_sched_getattr: id = NR_sched_getattr; break;
    case I386_uname: id = NR_uname; break;
    case I386_sysinfo: id = NR_sysinfo; break;
    case I386_times: id = NR_times; break;
    case I386_getrusage: id = NR_getrusage; break;
    case I386_wait4: id = NR_wait4; break;
    case I386_getrandom: id = NR_getrandom; break;
    case I386_prctl: id = NR_prctl; break;
    case I386_seccomp: id = NR_seccomp; break;
    case I386_ptrace: id = NR_ptrace; break;
    case I386_sched_yield: id = NR_sched_yield; break;
    case I386_sched_getaffinity: id = NR_sched_getaffinity; break;
    case I386_set_tid_address: id = NR_set_tid_address; break;
    case I386_set_robust_list: id = NR_set_robust_list; break;
    case I386_get_robust_list: id = NR_get_robust_list; break;
    case I386_getrlimit:
    case I386_ugetrlimit:
        lx_rlim32 = true;
        id = NR_getrlimit;
        break;
    case I386_setrlimit:
        lx_rlim32 = true;
        id = NR_setrlimit;
        break;
    case I386_prlimit64: id = NR_prlimit64; break;
    case I386_gettimeofday: id = NR_gettimeofday; break;
    case I386_clock_gettime:
        lx_ts32 = true;
        id = NR_clock_gettime;
        break;
    case I386_clock_gettime64: id = NR_clock_gettime; break;
    case I386_clock_getres:
        lx_ts32 = true;
        id = NR_clock_getres;
        break;
    case I386_clock_getres_time64: id = NR_clock_getres; break;
    case I386_nanosleep:
        lx_ts32 = true;
        id = NR_nanosleep;
        break;
    case I386_clock_nanosleep:
        lx_ts32 = true;
        id = NR_clock_nanosleep;
        break;
    case I386_clock_nanosleep_time64: id = NR_clock_nanosleep; break;
    case I386_futex:
        lx_ts32 = true;
        id = NR_futex;
        break;
    case I386_futex_time64: id = NR_futex; break;
    case I386_futex_waitv: id = NR_futex_waitv; break;
    case I386_futex_wake: id = NR_futex_wake; break;
    case I386_futex_wait: id = NR_futex_wait; break;
    case I386_futex_requeue: id = NR_futex_requeue; break;
    case I386_utimensat:
        lx_ts32 = true;
        id = NR_utimensat;
        b[0] = sx(a[0]);
        break;
    case I386_utimensat_time64:
        id = NR_utimensat;
        b[0] = sx(a[0]);
        break;
    case I386_epoll_create1: id = NR_epoll_create1; break;
    case I386_epoll_ctl: id = NR_epoll_ctl; break;
    case I386_epoll_wait:
        id = NR_epoll_pwait;
        b[4] = 0;
        b[5] = 0;
        break;
    case I386_epoll_pwait: id = NR_epoll_pwait; break;
    case I386_eventfd2: id = NR_eventfd2; break;
    case I386_timerfd_create: id = NR_timerfd_create; break;
    case I386_timerfd_settime:
        lx_ts32 = true;
        id = NR_timerfd_settime;
        break;
    case I386_timerfd_settime64: id = NR_timerfd_settime; break;
    case I386_timerfd_gettime:
        lx_ts32 = true;
        id = NR_timerfd_gettime;
        break;
    case I386_timerfd_gettime64: id = NR_timerfd_gettime; break;
    case I386_set_thread_area: return sys_set_thread_area(c, a[0]);
    case I386_get_thread_area: return sys_get_thread_area(c, a[0]);
    case I386_creat:
        id = NR_openat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = L_O_CREAT | L_O_WRONLY | L_O_TRUNC;
        b[3] = a[1];
        break;
    case I386_link:
        id = NR_linkat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = cwd;
        b[3] = a[1];
        b[4] = 0;
        break;
    case I386_symlink:
        id = NR_symlinkat;
        b[1] = cwd;
        b[2] = a[1];
        break;
    case I386_mknod:
        id = NR_mknodat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = a[1];
        b[3] = a[2];
        break;
    case I386_chown:
    case I386_lchown:
    case I386_chown32:
    case I386_lchown32:
        id = NR_fchownat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = nr == I386_chown || nr == I386_lchown ? uid16(a[1]) : a[1];
        b[3] = nr == I386_chown || nr == I386_lchown ? uid16(a[2]) : a[2];
        b[4] = nr == I386_lchown || nr == I386_lchown32 ? L_AT_SYMLINK_NOFOLLOW : 0;
        break;
    case I386_fchown:
        id = NR_fchown;
        b[1] = uid16(a[1]);
        b[2] = uid16(a[2]);
        break;
    case I386_fchown32: id = NR_fchown; break;
    case I386_fchmod: id = NR_fchmod; break;
    case I386_setxattr: id = NR_setxattr; break;
    case I386_lsetxattr: id = NR_lsetxattr; break;
    case I386_fsetxattr: id = NR_fsetxattr; break;
    case I386_getxattr: id = NR_getxattr; break;
    case I386_lgetxattr: id = NR_lgetxattr; break;
    case I386_fgetxattr: id = NR_fgetxattr; break;
    case I386_listxattr: id = NR_listxattr; break;
    case I386_llistxattr: id = NR_llistxattr; break;
    case I386_flistxattr: id = NR_flistxattr; break;
    case I386_removexattr: id = NR_removexattr; break;
    case I386_lremovexattr: id = NR_lremovexattr; break;
    case I386_fremovexattr: id = NR_fremovexattr; break;
    case I386_memfd_create: id = NR_memfd_create; break;
    case I386_close_range: id = NR_close_range; break;
    case I386_inotify_init1: id = NR_inotify_init1; break;
    case I386_inotify_add_watch: id = NR_inotify_add_watch; break;
    case I386_inotify_rm_watch: id = NR_inotify_rm_watch; break;
    case I386_mknodat:
        id = NR_mknodat;
        b[0] = sx(a[0]);
        break;
    case I386_fchownat:
        id = NR_fchownat;
        b[0] = sx(a[0]);
        break;
    case I386_linkat:
        id = NR_linkat;
        b[0] = sx(a[0]);
        b[2] = sx(a[2]);
        break;
    case I386_symlinkat:
        id = NR_symlinkat;
        b[1] = sx(a[1]);
        break;
    case I386_fchmodat2:
        id = NR_fchmodat2;
        b[0] = sx(a[0]);
        break;
    case I386_epoll_create:
        if ((int32_t)a[0] <= 0)
            return -L_EINVAL;
        id = NR_epoll_create1;
        b[0] = 0;
        break;
    case I386_inotify_init:
        id = NR_inotify_init1;
        b[0] = 0;
        break;
    case I386_truncate:
        id = NR_truncate;
        b[1] = sx(a[1]);
        break;
    case I386_ftruncate:
        id = NR_ftruncate;
        b[1] = sx(a[1]);
        break;
    case I386_truncate64:
        id = NR_truncate;
        b[1] = (a[2] << 32) | (a[1] & 0xffffffffu);
        break;
    case I386_fchdir: id = NR_fchdir; break;
    case I386_chroot: id = NR_chroot; break;
    case I386_sync: id = NR_sync; break;
    case I386_syncfs: id = NR_syncfs; break;
    case I386_sync_file_range:
        id = NR_sync_file_range;
        b[1] = (a[2] << 32) | (a[1] & 0xffffffffu);
        b[2] = (a[4] << 32) | (a[3] & 0xffffffffu);
        b[3] = a[5];
        break;
    case I386_fallocate:
        id = NR_fallocate;
        b[2] = (a[3] << 32) | (a[2] & 0xffffffffu);
        b[3] = (a[5] << 32) | (a[4] & 0xffffffffu);
        break;
    case I386_renameat2:
        id = NR_renameat2;
        b[0] = sx(a[0]);
        b[2] = sx(a[2]);
        break;
    case I386_faccessat2:
        id = NR_faccessat2;
        b[0] = sx(a[0]);
        break;
    case I386_oldstat: return lx_io_call(lx_fs_oldstat, c, mem, a);
    case I386_oldlstat: return lx_io_call(lx_fs_oldlstat, c, mem, a);
    case I386_oldfstat: return lx_io_call(lx_fs_oldfstat, c, mem, a);
    case I386_stat: return lx_io_call(lx_fs_stat32, c, mem, a);
    case I386_lstat: return lx_io_call(lx_fs_lstat32, c, mem, a);
    case I386_fstat: return lx_io_call(lx_fs_fstat32, c, mem, a);
    case I386_statfs64: return lx_io_call(lx_fs_statfs64, c, mem, a);
    case I386_fstatfs64: return lx_io_call(lx_fs_fstatfs64, c, mem, a);
    case I386_ustat: return lx_io_call(lx_fs_ustat, c, mem, a);
    case I386_umount: return lx_fs_umount(c, mem, a);
    case I386_sysfs: return lx_fs_sysfs(c, mem, a);
    case I386_statfs: return lx_io_call(lx_fs_statfs32, c, mem, a);
    case I386_fstatfs: return lx_io_call(lx_fs_fstatfs32, c, mem, a);
    case I386_uselib: return lx_io_call(lx_fs_uselib, c, mem, a);
    case I386_readdir: return lx_fs_readdir(c, mem, a);
    case I386_getdents: return lx_fs_getdents(c, mem, a);
    case I386_select: return lx_io_call(lx_fs_old_select, c, mem, a);
    case I386__newselect: return lx_io_call(lx_fs_select, c, mem, a);
    case I386_sendfile: return lx_io_call(lx_fs_sendfile32, c, mem, a);
    case I386_setfsuid:
    case I386_setfsgid: {
        int64_t r = lx_dispatch(c, mem, nr == I386_setfsuid ? NR_setfsuid : NR_setfsgid, (uint64_t[6]){ uid16(a[0]), 0, 0, 0, 0, 0 });
        return r > 0xffff ? 65534 : r;
    }
    case I386_setfsuid32: id = NR_setfsuid; break;
    case I386_setfsgid32: id = NR_setfsgid; break;
    case I386_preadv:
    case I386_pwritev:
    case I386_preadv2:
    case I386_pwritev2:
        id = nr == I386_preadv ? NR_preadv : nr == I386_pwritev ? NR_pwritev : nr == I386_preadv2 ? NR_preadv2 : NR_pwritev2;
        b[3] = (a[4] << 32) | (a[3] & 0xffffffffu);
        b[4] = 0;
        break;
    case I386_openat2: return lx_io_call(openat2_x86, c, mem, a);
    case I386_splice:
        id = NR_splice;
        b[0] = sx(a[0]);
        b[2] = sx(a[2]);
        break;
    case I386_tee: id = NR_tee; break;
    case I386_vmsplice: id = NR_vmsplice; break;
    case I386_copy_file_range: id = NR_copy_file_range; break;
    case I386_epoll_pwait2: id = NR_epoll_pwait2; break;
    case I386_io_setup: id = NR_io_setup; break;
    case I386_io_destroy: id = NR_io_destroy; break;
    case I386_io_getevents:
        lx_ts32 = true;
        id = NR_io_getevents;
        break;
    case I386_io_submit: id = NR_io_submit; break;
    case I386_io_cancel: id = NR_io_cancel; break;
    case I386_io_pgetevents:
        lx_ts32 = true;
        id = NR_io_pgetevents;
        break;
    case I386_io_pgetevents_time64: id = NR_io_pgetevents; break;
    case I386_ioprio_set: id = NR_ioprio_set; break;
    case I386_ioprio_get: id = NR_ioprio_get; break;
    case I386_signalfd:
        id = NR_signalfd4;
        b[0] = sx(a[0]);
        b[3] = 0;
        break;
    case I386_signalfd4:
        id = NR_signalfd4;
        b[0] = sx(a[0]);
        break;
    case I386_pidfd_open: id = NR_pidfd_open; break;
    case I386_pidfd_getfd: id = NR_pidfd_getfd; break;
    case I386_pivot_root: id = NR_pivot_root; break;
    case I386_fanotify_init: id = NR_fanotify_init; break;
    case I386_fanotify_mark: id = NR_fanotify_mark; break;
    case I386_process_vm_readv: id = NR_process_vm_readv; break;
    case I386_process_vm_writev: id = NR_process_vm_writev; break;
    case I386_userfaultfd: id = NR_userfaultfd; break;
    case I386_memfd_secret: id = NR_memfd_secret; break;
    case I386_perf_event_open: id = NR_perf_event_open; break;
    case I386_io_uring_setup: id = NR_io_uring_setup; break;
    case I386_io_uring_enter: id = NR_io_uring_enter; break;
    case I386_io_uring_register: id = NR_io_uring_register; break;
    case I386_landlock_create_ruleset: id = NR_landlock_create_ruleset; break;
    case I386_landlock_add_rule: id = NR_landlock_add_rule; break;
    case I386_landlock_restrict_self: id = NR_landlock_restrict_self; break;
    case I386_lsm_get_self_attr: id = NR_lsm_get_self_attr; break;
    case I386_lsm_set_self_attr: id = NR_lsm_set_self_attr; break;
    case I386_lsm_list_modules: id = NR_lsm_list_modules; break;
    case I386_name_to_handle_at: id = NR_name_to_handle_at; break;
    case I386_open_by_handle_at: id = NR_open_by_handle_at; break;
    case I386_open_tree: id = NR_open_tree; break;
    case I386_statmount: id = NR_statmount; break;
    case I386_listmount: id = NR_listmount; break;
    case I386_setxattrat: id = NR_setxattrat; break;
    case I386_getxattrat: id = NR_getxattrat; break;
    case I386_listxattrat: id = NR_listxattrat; break;
    case I386_removexattrat: id = NR_removexattrat; break;
    case I386_open_tree_attr: id = NR_open_tree_attr; break;
    case I386_file_getattr: id = NR_file_getattr; break;
    case I386_file_setattr: id = NR_file_setattr; break;
    case I386_quotactl: id = NR_quotactl; break;
    case I386_quotactl_fd: id = NR_quotactl_fd; break;
    case I386_mount: id = NR_mount; break;
    case I386_umount2: id = NR_umount2; break;
    case I386_swapon: id = NR_swapon; break;
    case I386_swapoff: id = NR_swapoff; break;
    case I386_move_mount:
        id = NR_move_mount;
        b[0] = sx(a[0]);
        b[2] = sx(a[2]);
        break;
    case I386_fsopen: id = NR_fsopen; break;
    case I386_fsconfig: id = NR_fsconfig; break;
    case I386_fsmount: id = NR_fsmount; break;
    case I386_fspick:
        id = NR_fspick;
        b[0] = sx(a[0]);
        break;
    case I386_mount_setattr:
        id = NR_mount_setattr;
        b[0] = sx(a[0]);
        break;
    case I386_eventfd:
        id = NR_eventfd2;
        b[1] = 0;
        break;
    case I386_sendfile64: id = NR_sendfile; break;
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
