/**
 * @file arch_arm.c
 * @brief The Linux layer on 32-bit Arm EABI (armel): `svc #0` entry (number
 * in r7, arguments in r0 to r6, the result in r0, -errno on failure), the
 * EABI system call numbers mapped to the layer's ids with the 32-bit layouts
 * compat.h packs and 64-bit arguments in even/odd register pairs (low word
 * first), the Arm private calls (breakpoint, cacheflush, set_tls, get_tls),
 * the thread pointer TPIDRURO, the kuser helpers at the top of the address
 * space, the rt signal frame with its VFP block, a 32-bit initial stack and a
 * 4 GiB guest address space. Registers are reached through the context of
 * relift/arm32/abi.h; lifted code calls the entries abi_arm.h declares.
 *
 * Each thread's thread pointer and exclusive reservation live in a record
 * the context's machine pointer holds (the CPU layer leaves it to the guest
 * layer). The kuser helpers are kernel code the program has none of: a call
 * to one misses dispatch, and the miss hook runs the helper's effect on the
 * registers and returns to lr. The same hook is the signal return of a
 * handler installed without SA_RESTORER, as the kernel's sigreturn code in
 * the vector page is. The layer assumes no C library: the thread pointer is
 * whatever set_tls or CLONE_SETTLS gave.
 */
#include "abi_arm.h"
#include "arch.h"
#include "arm32.h"
#include "compat.h"
#include "gorder.h"
#include "lxmisc.h"
#include "sys_fs.h"
#include "sys_keys.h"
#include "sys_proc.h"

#include <stdlib.h>
#include <string.h>

const char lx_arch_name[] = "arm";
const unsigned lx_arch_word = 4;
const bool lx_arch_big = false;
const char lx_arch_platform[] = "v6l";

_Static_assert(ARM_O_DIRECTORY == L_O_DIRECTORY && ARM_O_NOFOLLOW == L_O_NOFOLLOW && ARM_O_DIRECT == L_O_DIRECT &&
                   ARM_O_LARGEFILE == L_O_LARGEFILE,
               "the Arm open flags are the generic ones");

/** @brief FPSCR's mode bits (DN, FZ, RMode, STRIDE, LEN) and status bits (NZCV and the cumulative exceptions). */
#define FPSCR_CTRL 0x03F70000u
#define FPSCR_STAT 0xF000009Fu
/** @brief FPEXC.EN: the VFP is on. */
#define FPEXC_EN 0x40000000u
/** @brief The top of user space (TASK_SIZE of the 3G/1G split). */
#define TASK_TOP 0xbf000000u

static const rl_guest_desc linux_guest = {
    .name = "linux",
    .page_size = L_PAGE,
    .address_bits = 32,
    .tick_hz = 1000000000,
};

/** @brief A thread's Arm state outside the register context. */
typedef struct arm_thread {
    uint32_t tls;
    bool excl;
    uint32_t excl_addr;
    unsigned excl_size;
    uint64_t excl_value;
} arm_thread;

int rl_lx_arm_trampolined;
static int (*g_safepoint)(rl_ctx *c, uint8_t *mem);

/** @brief The thread record of c, made on first use; a static one when memory runs out (the program then shares it). */
static arm_thread *thread_of(rl_ctx *c)
{
    static arm_thread spare;
    if (!c->machine)
        c->machine = calloc(1, sizeof(arm_thread));
    return c->machine ? (arm_thread *)c->machine : &spare;
}

void rl_lx_arm_set_trampoline(int on) { rl_lx_arm_trampolined = on != 0; }

bool lx_arch_trampoline(void) { return rl_lx_arm_trampolined != 0; }

int lx_arch_core_init(void) { return rl_core_init(&linux_guest, rl_arm32_cpu()); }

int lx_arch_vm_init(rl_vm *vm) { return rl_vm_init_size(vm, 1ull << 32, 0); }

static uint32_t rd32(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static void wr32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }

/** @brief Returns from a kuser helper to lr, in the state its bit 0 names. */
static uint64_t kuser_return(rl_ctx *c)
{
    uint32_t lr = c->r[14];
    c->t = (uint8_t)(lr & 1u);
    return lr & ~1u;
}

/** @brief Sets N, Z, C and V as `rsbs r0, r3, #0` leaves them, and r0. */
static void kuser_rsbs(rl_ctx *c, uint32_t r3)
{
    uint32_t r0 = 0u - r3;
    c->r[0] = r0;
    c->r[3] = r3;
    c->n = (uint8_t)(r0 >> 31);
    c->z = r0 == 0;
    c->c = r3 == 0;
    c->v = r3 == 0x80000000u;
}

/**
 * @brief The miss hook: a call to a kuser helper (__kuser_cmpxchg64,
 * __kuser_memory_barrier, __kuser_cmpxchg, __kuser_get_tls) runs its effect;
 * any other address is the core's missed code.
 */
/// coverage: linux/syscalls-arm 0xffff0f60 0xffff0fa0 0xffff0fc0 0xffff0fe0 0xffff0ffc
static uint64_t kuser_miss(rl_ctx *c, uint8_t *mem)
{
    switch (c->pc) {
    case ARM_KUSER_GET_TLS:
        c->r[0] = thread_of(c)->tls;
        return kuser_return(c);
    case ARM_SIGRETURN_CODE:
        c->r[7] = ARM_rt_sigreturn;
        return (uint64_t)rl_lx_arm_svc(c, mem, ARM_SIGRETURN_CODE + 4u);
    case ARM_KUSER_MEMORY_BARRIER:
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        return kuser_return(c);
    case ARM_KUSER_CMPXCHG: {
        uint32_t want = c->r[0];
        uint32_t seen = want;
        uint32_t *p = (uint32_t *)(void *)(mem + c->r[2]);
        bool ok = __atomic_compare_exchange_n(p, &seen, c->r[1], false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
        kuser_rsbs(c, ok ? 0u : seen - want);
        return kuser_return(c);
    }
    case ARM_KUSER_CMPXCHG64: {
        uint64_t want, next;
        memcpy(&want, mem + c->r[0], 8);
        memcpy(&next, mem + c->r[1], 8);
        uint64_t seen = want;
        uint64_t *p = (uint64_t *)(void *)(mem + c->r[2]);
        bool ok = __atomic_compare_exchange_n(p, &seen, next, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
        uint32_t diff = (uint32_t)(seen ^ want) | (uint32_t)((seen ^ want) >> 32);
        kuser_rsbs(c, ok ? 0u : (diff ? diff : 1u));
        return kuser_return(c);
    }
    default:
        return (uint64_t)rl_core_miss(c, mem, c->pc, RL_HOST_RETURN_ADDRESS());
    }
}

/** @brief The trap hook of lifted code is the svc entry; the CPU layer's hooks are the safe point and the kuser miss. */
void lx_arch_install_hooks(void)
{
    g_safepoint = lx_safepoint;
    rl_arm32_set_miss(kuser_miss);
}

int rl_lx_arm_svc(rl_ctx *c, uint8_t *mem, uint32_t next)
{
    c->pc = next;
    return lx_syscall_entry(c, mem);
}

uint32_t rl_lx_arm_tls(rl_ctx *c) { return thread_of(c)->tls; }

uint64_t rl_lx_arm_excl_load(rl_ctx *c, uint8_t *mem, uint32_t a, unsigned n)
{
    arm_thread *t = thread_of(c);
    uint8_t *p = mem + a;
    uint64_t v;
    switch (n) {
    case 1: v = __atomic_load_n(p, __ATOMIC_SEQ_CST); break;
    case 2: v = __atomic_load_n((uint16_t *)(void *)p, __ATOMIC_SEQ_CST); break;
    case 4: v = __atomic_load_n((uint32_t *)(void *)p, __ATOMIC_SEQ_CST); break;
    default: v = __atomic_load_n((uint64_t *)(void *)p, __ATOMIC_SEQ_CST); break;
    }
    t->excl = true;
    t->excl_addr = a;
    t->excl_size = n;
    t->excl_value = v;
    return v;
}

uint32_t rl_lx_arm_excl_store(rl_ctx *c, uint8_t *mem, uint32_t a, unsigned n, uint64_t v)
{
    arm_thread *t = thread_of(c);
    if (!t->excl || t->excl_addr != a || t->excl_size != n)
        return 1u;
    t->excl = false;
    uint8_t *p = mem + a;
    bool ok;
    switch (n) {
    case 1: {
        uint8_t e = (uint8_t)t->excl_value;
        ok = __atomic_compare_exchange_n(p, &e, (uint8_t)v, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
        break;
    }
    case 2: {
        uint16_t e = (uint16_t)t->excl_value;
        ok = __atomic_compare_exchange_n((uint16_t *)(void *)p, &e, (uint16_t)v, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
        break;
    }
    case 4: {
        uint32_t e = (uint32_t)t->excl_value;
        ok = __atomic_compare_exchange_n((uint32_t *)(void *)p, &e, (uint32_t)v, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
        break;
    }
    default: {
        uint64_t e = t->excl_value;
        ok = __atomic_compare_exchange_n((uint64_t *)(void *)p, &e, v, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
        break;
    }
    }
    return ok ? 0u : 1u;
}

void rl_lx_arm_clrex(rl_ctx *c, unsigned g)
{
    if (g)
        thread_of(c)->excl = false;
}

void rl_lx_arm_hint(rl_ctx *c, unsigned g)
{
    (void)c;
    (void)g;
}

void rl_lx_arm_fence(unsigned g)
{
    if (g)
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

uint32_t rl_lx_arm_cp_read(rl_ctx *c, uint32_t key)
{
    rl_guest_fatal(c, "coprocessor", "a coprocessor read (key 0x%x) that user mode may not make", key);
    return 0;
}

void rl_lx_arm_privileged(rl_ctx *c, uint32_t key, unsigned g)
{
    if (g)
        rl_guest_fatal(c, "privileged", "an instruction user mode may not run (key 0x%x)", key);
}

int rl_lx_arm_vfp_vector(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn)
{
    (void)mem;
    return rl_guest_stop_at(c, "vfp vector", pc, "VFP short-vector operation 0x%08x at 0x%08llx with FPSCR.LEN or STRIDE set", insn,
                            (unsigned long long)pc);
}

/** @brief A lifted function whose guest bytes were written: armel has no run-time code engine, so the program stops with a report. */
uint64_t rl_rtcode_enter(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return (uint64_t)rl_guest_fatal(c, "code", "the program rewrote lifted code at 0x%08x; armel programs have no run-time lift", c->pc);
}

uint64_t rl_lx_arm_preempt_resume(rl_ctx *c, uint8_t *mem)
{
    rl_preempt_clear(c);
    uint64_t pc = c->pc;
    if (g_safepoint && g_safepoint(c, mem) != RL_OK)
        return RL_PENDING;
    RL_JUMP(pc, pc);
}

/**
 * @brief Calls the handler at entry as a nested host frame that ends when it
 * jumps to the lr it was given (the restorer); a sigreturn through the
 * restorer ends it too (lx_sigreturn leaves RL_PEND_RETURN).
 */
int lx_arch_call_guest(rl_ctx *c, uint8_t *mem, uint64_t entry)
{
    uint32_t ret = c->r[14] & ~1u;
    int r = rl_arm32_call_guest(c, mem, (uint32_t)entry, ret);
    if (r == RL_PENDING && c->pend.kind == RL_PEND_RETURN) {
        c->pend.kind = RL_PEND_NONE;
        r = RL_OK;
    }
    return r;
}

int lx_arch_start_guest(rl_ctx *c, uint8_t *mem, uint64_t entry) { return rl_arm32_run(c, mem, entry); }

void lx_arch_sys_args(const rl_ctx *c, uint32_t *nr, uint64_t a[6])
{
    *nr = c->r[7];
    for (int i = 0; i < 6; i++)
        a[i] = c->r[i];
}

void lx_arch_sys_result(rl_ctx *c, int64_t r) { c->r[0] = (uint32_t)r; }

void lx_arch_sys_restart(rl_ctx *c, uint32_t nr, const uint64_t a[6])
{
    c->r[7] = nr;
    c->r[0] = (uint32_t)a[0];
    thread_of(c)->excl = false;
}

void lx_arch_sys_begin(rl_ctx *c) { thread_of(c)->excl = false; }

bool lx_arch_traces_path(uint32_t nr) { return nr == ARM_open || nr == ARM_openat || nr == ARM_access || nr == ARM_stat64; }

uint64_t lx_arch_trap_bias(void) { return 0; }

uint64_t lx_arch_sp(const rl_ctx *c) { return c->r[13]; }

void lx_arch_set_sp(rl_ctx *c, uint64_t sp) { c->r[13] = (uint32_t)sp; }

uint64_t lx_arch_pc(const rl_ctx *c) { return c->pc; }

void lx_arch_set_pc(rl_ctx *c, uint64_t pc) { c->pc = (uint32_t)pc; }

uint64_t lx_arch_after_trap(const rl_ctx *c) { return c->pc; }

size_t lx_arch_aux_extra(const rl_linux_program *p, uint64_t (*out)[2])
{
    size_t n = 0;
    out[n][0] = L_AT_HWCAP;
    out[n++][1] = p->hwcap;
    out[n][0] = L_AT_HWCAP2;
    out[n++][1] = p->hwcap2;
    return n;
}

/** @brief Maps the kuser helper page: read and execute, its version word at 0xffff0ffc. */
int lx_arch_map_extra(void)
{
    if (lx_map(ARM_KUSER_PAGE, L_PAGE, L_PROT_READ | L_PROT_WRITE) != 0)
        return -1;
    uint32_t version = ARM_KUSER_HELPERS;
    rl_vm_kernel_write(&lx.vm, ARM_KUSER_VERSION, &version, 4);
    return rl_vm_set(&lx.vm, ARM_KUSER_PAGE, L_PAGE, RL_VM_RX, 1, RL_VM_KEEP);
}

uint64_t lx_arch_space_top(const rl_vm *vm) { return vm->size < TASK_TOP ? vm->size : TASK_TOP; }

uint64_t lx_arch_frame_bytes(void) { return ARM_FRAME_BYTES; }

uint64_t lx_arch_frame_place(uint64_t sp) { return (sp - ARM_FRAME_BYTES) & ~7ull; }

int lx_arch_frame_build(rl_ctx *c, uint8_t *mem, uint64_t frame, int sig, const lx_pending_sig *p, const lx_sigaction *act, uint64_t resume)
{
    uint8_t *f = mem + frame;
    memset(f, 0, ARM_FRAME_BYTES);
    int32_t head[3] = { sig, 0, p->code };
    lx_fill_siginfo(f + ARM_FRAME_INFO, head, (uint32_t)p->pid, p->uid);
    uint8_t *uc = f + ARM_FRAME_UC;
    int32_t ss_flags = lx_cur()->on_altstack ? L_SS_ONSTACK : (lx_cur()->altstack_size ? 0 : L_SS_DISABLE);
    wr32(uc + ARM_UC_STACK, (uint32_t)lx_cur()->altstack_sp);
    wr32(uc + ARM_UC_STACK + 4, (uint32_t)ss_flags);
    wr32(uc + ARM_UC_STACK + 8, (uint32_t)lx_cur()->altstack_size);
    uint8_t *sc = uc + ARM_UC_MCONTEXT;
    wr32(sc + ARM_SC_OLDMASK, (uint32_t)lx_cur()->blocked);
    for (int i = 0; i < 15; i++)
        wr32(sc + ARM_SC_R0 + 4 * i, c->r[i]);
    wr32(sc + ARM_SC_PC, (uint32_t)resume);
    wr32(sc + ARM_SC_CPSR, rl_arm32_cpsr(c));
    memcpy(uc + ARM_UC_SIGMASK, &lx_cur()->blocked, 8);
    uint8_t *vfp = uc + ARM_UC_REGSPACE;
    wr32(vfp, ARM_VFP_MAGIC);
    wr32(vfp + 4, ARM_VFP_BYTES);
    memcpy(vfp + ARM_VFP_REGS, c->d, 256);
    wr32(vfp + ARM_VFP_FPSCR, (c->fpscr_ctrl & FPSCR_CTRL) | (c->fpscr_stat & FPSCR_STAT));
    wr32(vfp + ARM_VFP_FPEXC, FPEXC_EN);
    c->r[0] = (uint32_t)sig;
    c->r[1] = (uint32_t)(frame + ARM_FRAME_INFO);
    c->r[2] = (uint32_t)(frame + ARM_FRAME_UC);
    c->r[13] = (uint32_t)frame;
    c->r[14] = (act->flags & L_SA_RESTORER) ? (uint32_t)act->restorer : ARM_SIGRETURN_CODE;
    c->t = (uint8_t)(act->handler & 1u);
    return 0;
}

uint64_t lx_arch_frame_restore(rl_ctx *c, uint8_t *mem, uint64_t frame, uint64_t *mask)
{
    const uint8_t *uc = mem + frame + ARM_FRAME_UC;
    const uint8_t *sc = uc + ARM_UC_MCONTEXT;
    for (int i = 0; i < 15; i++)
        c->r[i] = rd32(sc + ARM_SC_R0 + 4 * i);
    uint32_t cpsr = rd32(sc + ARM_SC_CPSR);
    c->n = (uint8_t)(cpsr >> 31);
    c->z = (uint8_t)((cpsr >> 30) & 1u);
    c->c = (uint8_t)((cpsr >> 29) & 1u);
    c->v = (uint8_t)((cpsr >> 28) & 1u);
    c->t = (uint8_t)((cpsr >> 5) & 1u);
    c->psr_rsvd = (c->psr_rsvd & ~0x080F0000u) | (cpsr & 0x080F0000u);
    const uint8_t *vfp = uc + ARM_UC_REGSPACE;
    if (rd32(vfp) == ARM_VFP_MAGIC && rd32(vfp + 4) == ARM_VFP_BYTES) {
        memcpy(c->d, vfp + ARM_VFP_REGS, 256);
        uint32_t fpscr = rd32(vfp + ARM_VFP_FPSCR);
        c->fpscr_ctrl = fpscr & FPSCR_CTRL;
        c->fpscr_stat = fpscr & FPSCR_STAT;
    }
    memcpy(mask, uc + ARM_UC_SIGMASK, 8);
    uint32_t pc = rd32(sc + ARM_SC_PC);
    return c->t ? pc & ~1u : pc & ~3u;
}

void lx_arch_redirect(rl_ctx *c, uint64_t resume_from) { c->pc = (uint32_t)resume_from; }

/** @brief Copies the user-visible state of c into n: the registers, the flags, the VFP registers and FPSCR. */
static void copy_regs(rl_ctx *n, const rl_ctx *c)
{
    memcpy(n->r, c->r, sizeof n->r);
    n->n = c->n;
    n->z = c->z;
    n->c = c->c;
    n->v = c->v;
    n->t = c->t;
    n->m = c->m;
    n->i = c->i;
    n->f = c->f;
    n->psr_rsvd = c->psr_rsvd;
    memcpy(n->d, c->d, sizeof n->d);
    n->fpscr_ctrl = c->fpscr_ctrl;
    n->fpscr_stat = c->fpscr_stat;
}

int lx_arch_clone_regs(rl_ctx *n, const rl_ctx *c, uint64_t flags, const uint64_t a[6])
{
    copy_regs(n, c);
    arm_thread *t = calloc(1, sizeof *t);
    if (!t)
        return -L_ENOMEM;
    t->tls = c->machine ? ((const arm_thread *)c->machine)->tls : 0;
    if (flags & L_CLONE_SETTLS)
        t->tls = (uint32_t)a[3];
    n->machine = t;
    n->r[0] = 0;
    if (a[1])
        n->r[13] = (uint32_t)a[1];
    n->pc = c->pc;
    return 0;
}

unsigned lx_arch_clone_ctid_arg(void) { return 4; }

int lx_arch_fork_regs(rl_ctx *c, uint64_t flags, const uint64_t a[6])
{
    if (flags & L_CLONE_SETTLS)
        thread_of(c)->tls = (uint32_t)a[3];
    if (a[1])
        c->r[13] = (uint32_t)a[1];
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
    c->r[13] = (uint32_t)sp;
    c->n = c->z = c->c = c->v = 0;
    c->t = (uint8_t)(entry & 1u);
    c->m = RL_ARM32_USR;
    c->i = 0;
    c->f = 0;
    c->psr_rsvd = 0;
    c->fpscr_ctrl = 0;
    c->fpscr_stat = 0;
    c->pc = (uint32_t)(entry & ~1u);
    thread_of(c);
}

const struct rl_gdb_cpu *lx_arch_gdb(void) { return NULL; }

static uint64_t sx(uint64_t v) { return (uint64_t)(int64_t)(int32_t)v; }

/** @brief A 64-bit argument in an even/odd register pair, low word first (the EABI's little-endian order). */
static uint64_t pair(uint64_t lo, uint64_t hi) { return (hi << 32) | (lo & 0xffffffffu); }

/** @brief A 16-bit uid or gid argument widened, keeping -1 as -1. */
static uint64_t uid16(uint64_t v) { return (uint16_t)v == 0xffff ? (uint64_t)(uint32_t)-1 : (uint16_t)v; }

/** @brief struct statfs64 of Arm from the layer's generic struct statfs at g: packed, 84 bytes. */
static void pack_statfs64(uint8_t *o, const uint8_t *g)
{
    memset(o, 0, ARM_STATFS64_BYTES);
    memcpy(o + 0, g + 0, 4);
    memcpy(o + 4, g + 8, 4);
    memcpy(o + 8, g + 16, 40);
    memcpy(o + 48, g + 56, 8);
    memcpy(o + 56, g + 64, 4);
    memcpy(o + 60, g + 72, 4);
    memcpy(o + 64, g + 80, 4);
}

/**
 * @brief statfs64 and fstatfs64: the layer's statfs into scratch guest
 * memory below the stack (which user code may not rely on), then the Arm
 * layout into buf. sz must be the structure's size.
 */
static int64_t statfs64(rl_ctx *c, uint8_t *mem, uint32_t id, uint64_t what, uint64_t sz, uint64_t buf)
{
    if (sz != ARM_STATFS64_BYTES)
        return -L_EINVAL;
    uint64_t tmp = (c->r[13] - 512u) & ~7ull;
    uint8_t keep[120];
    if (!lx_get(keep, tmp, sizeof keep))
        return -L_EFAULT;
    int64_t r = lx_dispatch(c, mem, id, (uint64_t[6]){ what, tmp, 0, 0, 0, 0 });
    uint8_t g[120], o[ARM_STATFS64_BYTES];
    bool got = r == 0 && lx_get(g, tmp, sizeof g);
    lx_put(tmp, keep, sizeof keep);
    if (r != 0)
        return r;
    if (!got)
        return -L_EFAULT;
    pack_statfs64(o, g);
    return lx_put(buf, o, sizeof o) ? 0 : -L_EFAULT;
}

int64_t lx_arch_syscall(rl_ctx *c, uint8_t *mem, uint32_t nr, const uint64_t a[6])
{
    uint64_t b[6];
    memcpy(b, a, sizeof b);
    uint32_t id = NR_unmapped | nr;
    const uint64_t cwd = (uint64_t)(int64_t)L_AT_FDCWD;
    /// coverage:region linux/syscalls-arm via=linux/syscalls-arm64@id
    switch (nr) {
    case ARM_exit: id = NR_exit; break;
    case ARM_exit_group: id = NR_exit_group; break;
    case ARM_read: id = NR_read; break;
    case ARM_write: id = NR_write; break;
    case ARM_close: id = NR_close; break;
    case ARM_open:
        id = NR_openat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = a[1];
        b[3] = a[2];
        break;
    case ARM_openat:
        id = NR_openat;
        b[0] = sx(a[0]);
        break;
    case ARM_lseek:
        id = NR_lseek;
        b[1] = sx(a[1]);
        break;
    case ARM_llseek: {
        b[1] = pair(a[2], a[1]);
        b[2] = a[4];
        int64_t r = lx_dispatch(c, mem, NR_lseek, b);
        if (r < 0)
            return r;
        return lx_put_u64(a[3], (uint64_t)r) ? 0 : -L_EFAULT;
    }
    case ARM_pread64:
    case ARM_pwrite64:
        id = nr == ARM_pread64 ? NR_pread64 : NR_pwrite64;
        b[3] = pair(a[4], a[5]);
        break;
    case ARM_ftruncate:
        id = NR_ftruncate;
        b[1] = sx(a[1]);
        break;
    case ARM_ftruncate64:
        id = NR_ftruncate;
        b[1] = pair(a[2], a[3]);
        break;
    case ARM_readv: id = NR_readv; break;
    case ARM_writev: id = NR_writev; break;
    case ARM_stat64:
    case ARM_lstat64:
        id = NR_newfstatat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = a[1];
        b[3] = nr == ARM_lstat64 ? L_AT_SYMLINK_NOFOLLOW : 0;
        break;
    case ARM_fstat64: id = NR_fstat; break;
    case ARM_fstatat64:
        id = NR_newfstatat;
        b[0] = sx(a[0]);
        break;
    case ARM_statx:
        id = NR_statx;
        b[0] = sx(a[0]);
        break;
    case ARM_statfs64: return statfs64(c, mem, NR_statfs, a[0], a[1], a[2]);
    case ARM_fstatfs64: return statfs64(c, mem, NR_fstatfs, a[0], a[1], a[2]);
    case ARM_access:
        id = NR_faccessat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = a[1];
        b[3] = 0;
        break;
    case ARM_faccessat:
        id = NR_faccessat;
        b[0] = sx(a[0]);
        b[3] = 0;
        break;
    case ARM_mkdir:
        id = NR_mkdirat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = a[1];
        break;
    case ARM_mkdirat:
        id = NR_mkdirat;
        b[0] = sx(a[0]);
        break;
    case ARM_mknodat:
        id = NR_mknodat;
        b[0] = sx(a[0]);
        break;
    case ARM_unlink:
    case ARM_rmdir:
        id = NR_unlinkat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = nr == ARM_rmdir ? L_AT_REMOVEDIR : 0;
        break;
    case ARM_unlinkat:
        id = NR_unlinkat;
        b[0] = sx(a[0]);
        break;
    case ARM_rename:
        id = NR_renameat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = cwd;
        b[3] = a[1];
        break;
    case ARM_renameat:
        id = NR_renameat;
        b[0] = sx(a[0]);
        b[2] = sx(a[2]);
        break;
    case ARM_link:
        id = NR_linkat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = cwd;
        b[3] = a[1];
        b[4] = 0;
        break;
    case ARM_linkat:
        id = NR_linkat;
        b[0] = sx(a[0]);
        b[2] = sx(a[2]);
        break;
    case ARM_symlink:
        id = NR_symlinkat;
        b[0] = a[0];
        b[1] = cwd;
        b[2] = a[1];
        break;
    case ARM_symlinkat:
        id = NR_symlinkat;
        b[1] = sx(a[1]);
        break;
    case ARM_readlink:
        id = NR_readlinkat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = a[1];
        b[3] = a[2];
        break;
    case ARM_readlinkat:
        id = NR_readlinkat;
        b[0] = sx(a[0]);
        break;
    case ARM_chmod:
        id = NR_fchmodat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = a[1];
        b[3] = 0;
        break;
    case ARM_fchmod: id = NR_fchmod; break;
    case ARM_fchmodat:
        id = NR_fchmodat;
        b[0] = sx(a[0]);
        b[3] = 0;
        break;
    case ARM_fchmodat2:
        id = NR_fchmodat2;
        b[0] = sx(a[0]);
        break;
    case ARM_fchown32: id = NR_fchown; break;
    case ARM_chown32:
    case ARM_lchown32:
        id = NR_fchownat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = a[1];
        b[3] = a[2];
        b[4] = nr == ARM_lchown32 ? L_AT_SYMLINK_NOFOLLOW : 0;
        break;
    case ARM_fchownat:
        id = NR_fchownat;
        b[0] = sx(a[0]);
        break;
    case ARM_utimensat:
        lx_ts32 = true;
        id = NR_utimensat;
        b[0] = sx(a[0]);
        break;
    case ARM_utimensat_time64:
        id = NR_utimensat;
        b[0] = sx(a[0]);
        break;
    case ARM_setxattr: id = NR_setxattr; break;
    case ARM_lsetxattr: id = NR_lsetxattr; break;
    case ARM_fsetxattr: id = NR_fsetxattr; break;
    case ARM_getxattr: id = NR_getxattr; break;
    case ARM_lgetxattr: id = NR_lgetxattr; break;
    case ARM_fgetxattr: id = NR_fgetxattr; break;
    case ARM_listxattr: id = NR_listxattr; break;
    case ARM_llistxattr: id = NR_llistxattr; break;
    case ARM_flistxattr: id = NR_flistxattr; break;
    case ARM_removexattr: id = NR_removexattr; break;
    case ARM_lremovexattr: id = NR_lremovexattr; break;
    case ARM_fremovexattr: id = NR_fremovexattr; break;
    case ARM_chdir: id = NR_chdir; break;
    case ARM_getcwd: id = NR_getcwd; break;
    case ARM_dup: id = NR_dup; break;
    case ARM_dup2:
        if (a[0] == a[1])
            return lx_dispatch(c, mem, NR_fcntl, (uint64_t[6]){ a[0], L_F_GETFD, 0, 0, 0, 0 }) < 0 ? -L_EBADF : (int64_t)a[1];
        id = NR_dup3;
        b[2] = 0;
        break;
    case ARM_dup3: id = NR_dup3; break;
    case ARM_pipe:
        id = NR_pipe2;
        b[1] = 0;
        break;
    case ARM_pipe2: id = NR_pipe2; break;
    case ARM_ioctl: id = NR_ioctl; break;
    case ARM_umask: id = NR_umask; break;
    case ARM_fsync: id = NR_fsync; break;
    case ARM_fdatasync: id = NR_fdatasync; break;
    case ARM_flock: id = NR_flock; break;
    case ARM_getdents64: id = NR_getdents64; break;
    case ARM_fcntl:
    case ARM_fcntl64: id = NR_fcntl; break;
    case ARM_inotify_init1: id = NR_inotify_init1; break;
    case ARM_inotify_add_watch: id = NR_inotify_add_watch; break;
    case ARM_inotify_rm_watch: id = NR_inotify_rm_watch; break;
    case ARM_poll: id = NR_poll_ms; break;
    case ARM_ppoll:
        lx_ts32 = true;
        id = NR_ppoll;
        break;
    case ARM_ppoll_time64: id = NR_ppoll; break;
    case ARM_pselect6:
        lx_ts32 = true;
        id = NR_pselect6;
        break;
    case ARM_pselect6_time64: id = NR_pselect6; break;
    case ARM_brk: id = NR_brk; break;
    case ARM_munmap: id = NR_munmap; break;
    case ARM_mprotect: id = NR_mprotect; break;
    case ARM_mremap: id = NR_mremap; break;
    case ARM_madvise: id = NR_madvise; break;
    case ARM_mmap2:
        id = NR_mmap;
        b[5] = a[5] << 12;
        break;
    case ARM_clone: id = NR_clone; break;
    case ARM_fork:
        id = NR_clone;
        b[0] = L_SIGCHLD;
        b[1] = 0;
        break;
    case ARM_vfork:
        id = NR_clone;
        b[0] = L_CLONE_VM | L_CLONE_VFORK | L_SIGCHLD;
        b[1] = 0;
        break;
    case ARM_clone3: id = NR_clone3; break;
    case ARM_execve: id = NR_execve; break;
    case ARM_execveat: id = NR_execveat; break;
    case ARM_pause:
        id = NR_ppoll;
        b[0] = b[1] = b[2] = b[3] = 0;
        b[4] = 8;
        break;
    case ARM_wait4: id = NR_wait4; break;
    case ARM_socket: id = NR_socket; break;
    case ARM_socketpair: id = NR_socketpair; break;
    case ARM_bind: id = NR_bind; break;
    case ARM_connect: id = NR_connect; break;
    case ARM_listen: id = NR_listen; break;
    case ARM_accept: id = NR_accept; break;
    case ARM_accept4: id = NR_accept4; break;
    case ARM_getsockopt: id = NR_getsockopt; break;
    case ARM_setsockopt: id = NR_setsockopt; break;
    case ARM_getsockname: id = NR_getsockname; break;
    case ARM_getpeername: id = NR_getpeername; break;
    case ARM_send:
        id = NR_sendto;
        b[4] = 0;
        b[5] = 0;
        break;
    case ARM_sendto: id = NR_sendto; break;
    case ARM_sendmsg: id = NR_sendmsg; break;
    case ARM_recv:
        id = NR_recvfrom;
        b[4] = 0;
        b[5] = 0;
        break;
    case ARM_recvfrom: id = NR_recvfrom; break;
    case ARM_recvmsg: id = NR_recvmsg; break;
    case ARM_shutdown: id = NR_shutdown; break;
    case ARM_sendfile: return lx_io_call(lx_fs_sendfile32, c, mem, a);
    case ARM_close_range: id = NR_close_range; break;
    case ARM_memfd_create: id = NR_memfd_create; break;
    case ARM_rseq: id = NR_rseq; break;
    case ARM_sigreturn:
    case ARM_rt_sigreturn: id = NR_rt_sigreturn; break;
    case ARM_rt_sigaction: id = NR_rt_sigaction; break;
    case ARM_rt_sigprocmask: id = NR_rt_sigprocmask; break;
    case ARM_rt_sigpending: id = NR_rt_sigpending; break;
    case ARM_rt_sigsuspend: id = NR_rt_sigsuspend; break;
    case ARM_rt_sigtimedwait:
        lx_ts32 = true;
        id = NR_rt_sigtimedwait;
        break;
    case ARM_rt_sigtimedwait_time64: id = NR_rt_sigtimedwait; break;
    case ARM_sigaltstack: id = NR_sigaltstack; break;
    case ARM_kill: id = NR_kill; break;
    case ARM_tkill: id = NR_tkill; break;
    case ARM_tgkill: id = NR_tgkill; break;
    case ARM_getpid: id = NR_getpid; break;
    case ARM_getppid: id = NR_getppid; break;
    case ARM_gettid: id = NR_gettid; break;
    case ARM_getuid:
    case ARM_getuid32: id = NR_getuid; break;
    case ARM_geteuid:
    case ARM_geteuid32: id = NR_geteuid; break;
    case ARM_getgid:
    case ARM_getgid32: id = NR_getgid; break;
    case ARM_getegid:
    case ARM_getegid32: id = NR_getegid; break;
    case ARM_getresuid32: id = NR_getresuid; break;
    case ARM_getresgid32: id = NR_getresgid; break;
    case ARM_setpgid: id = NR_setpgid; break;
    case ARM_getpgid: id = NR_getpgid; break;
    case ARM_setsid: id = NR_setsid; break;
    case ARM_getsid: id = NR_getsid; break;
    case ARM_getpriority: id = NR_getpriority; break;
    case ARM_setpriority: id = NR_setpriority; break;
    case ARM_uname: {
        int64_t r = lx_dispatch(c, mem, NR_uname, b);
        static const char machine[65] = "armv6l";
        return r == 0 && !lx_put(a[0] + 4 * 65, machine, sizeof machine) ? -L_EFAULT : r;
    }
    case ARM_sysinfo: id = NR_sysinfo; break;
    case ARM_times: id = NR_times; break;
    case ARM_getrusage: id = NR_getrusage; break;
    case ARM_getrandom: id = NR_getrandom; break;
    case ARM_prctl: id = NR_prctl; break;
    case ARM_seccomp: id = NR_seccomp; break;
    case ARM_ptrace: id = NR_ptrace; break;
    case ARM_sched_yield: id = NR_sched_yield; break;
    case ARM_sched_getscheduler: id = NR_sched_getscheduler; break;
    case ARM_sched_getaffinity: id = NR_sched_getaffinity; break;
    case ARM_sched_setaffinity: id = NR_sched_setaffinity; break;
    case ARM_set_tid_address: id = NR_set_tid_address; break;
    case ARM_set_robust_list: id = NR_set_robust_list; break;
    case ARM_get_robust_list: id = NR_get_robust_list; break;
    case ARM_ugetrlimit:
        lx_rlim32 = true;
        id = NR_getrlimit;
        break;
    case ARM_setrlimit:
        lx_rlim32 = true;
        id = NR_setrlimit;
        break;
    case ARM_prlimit64: id = NR_prlimit64; break;
    case ARM_getitimer: id = NR_getitimer; break;
    case ARM_setitimer: id = NR_setitimer; break;
    case ARM_gettimeofday: id = NR_gettimeofday; break;
    case ARM_clock_gettime:
        lx_ts32 = true;
        id = NR_clock_gettime;
        break;
    case ARM_clock_gettime64: id = NR_clock_gettime; break;
    case ARM_clock_getres:
        lx_ts32 = true;
        id = NR_clock_getres;
        break;
    case ARM_clock_getres_time64: id = NR_clock_getres; break;
    case ARM_nanosleep:
        lx_ts32 = true;
        id = NR_nanosleep;
        break;
    case ARM_clock_nanosleep:
        lx_ts32 = true;
        id = NR_clock_nanosleep;
        break;
    case ARM_clock_nanosleep_time64: id = NR_clock_nanosleep; break;
    case ARM_futex:
        lx_ts32 = true;
        id = NR_futex;
        break;
    case ARM_futex_time64: id = NR_futex; break;
    case ARM_futex_waitv: id = NR_futex_waitv; break;
    case ARM_futex_wake: id = NR_futex_wake; break;
    case ARM_futex_wait: id = NR_futex_wait; break;
    case ARM_futex_requeue: id = NR_futex_requeue; break;
    case ARM_epoll_create1: id = NR_epoll_create1; break;
    case ARM_epoll_ctl: id = NR_epoll_ctl; break;
    case ARM_epoll_wait:
        id = NR_epoll_pwait;
        b[4] = 0;
        b[5] = 0;
        break;
    case ARM_epoll_pwait: id = NR_epoll_pwait; break;
    case ARM_eventfd2: id = NR_eventfd2; break;
    case ARM_timerfd_create: id = NR_timerfd_create; break;
    case ARM_timerfd_settime:
        lx_ts32 = true;
        id = NR_timerfd_settime;
        break;
    case ARM_timerfd_settime64: id = NR_timerfd_settime; break;
    case ARM_timerfd_gettime:
        lx_ts32 = true;
        id = NR_timerfd_gettime;
        break;
    case ARM_timerfd_gettime64: id = NR_timerfd_gettime; break;
    case ARM_truncate:
        id = NR_truncate;
        b[1] = sx(a[1]);
        break;
    case ARM_truncate64:
        id = NR_truncate;
        b[1] = pair(a[2], a[3]);
        break;
    case ARM_fchdir: id = NR_fchdir; break;
    case ARM_chroot: id = NR_chroot; break;
    case ARM_sync: id = NR_sync; break;
    case ARM_syncfs: id = NR_syncfs; break;
    case ARM_arm_sync_file_range:
        id = NR_sync_file_range;
        b[1] = pair(a[2], a[3]);
        b[2] = pair(a[4], a[5]);
        b[3] = a[1];
        break;
    case ARM_fallocate:
        id = NR_fallocate;
        b[2] = pair(a[2], a[3]);
        b[3] = pair(a[4], a[5]);
        break;
    case ARM_renameat2:
        id = NR_renameat2;
        b[0] = sx(a[0]);
        b[2] = sx(a[2]);
        break;
    case ARM_faccessat2:
        id = NR_faccessat2;
        b[0] = sx(a[0]);
        break;
    case ARM_openat2:
        id = NR_openat2;
        b[0] = sx(a[0]);
        break;
    case ARM_preadv:
    case ARM_pwritev:
    case ARM_preadv2:
    case ARM_pwritev2:
        id = nr == ARM_preadv ? NR_preadv : nr == ARM_pwritev ? NR_pwritev : nr == ARM_preadv2 ? NR_preadv2 : NR_pwritev2;
        b[3] = pair(a[3], a[4]);
        b[4] = nr == ARM_preadv2 || nr == ARM_pwritev2 ? a[5] : 0;
        break;
    case ARM_splice:
        id = NR_splice;
        b[0] = sx(a[0]);
        b[2] = sx(a[2]);
        break;
    case ARM_tee: id = NR_tee; break;
    case ARM_vmsplice: id = NR_vmsplice; break;
    case ARM_copy_file_range: id = NR_copy_file_range; break;
    case ARM_capget: id = NR_capget; break;
    case ARM_capset: id = NR_capset; break;
    case ARM_setuid32: id = NR_setuid; break;
    case ARM_setgid32: id = NR_setgid; break;
    case ARM_setreuid32: id = NR_setreuid; break;
    case ARM_setregid32: id = NR_setregid; break;
    case ARM_setresuid32: id = NR_setresuid; break;
    case ARM_setresgid32: id = NR_setresgid; break;
    case ARM_setfsuid32: id = NR_setfsuid; break;
    case ARM_setfsgid32: id = NR_setfsgid; break;
    case ARM_getgroups32: id = NR_getgroups; break;
    case ARM_setgroups32: id = NR_setgroups; break;
    case ARM_restart_syscall: id = NR_restart_syscall; break;
    case ARM_mount: id = NR_mount; break;
    case ARM_nice: id = NR_nice; break;
    case ARM_acct: id = NR_acct; break;
    case ARM_umount2: id = NR_umount2; break;
    case ARM_sethostname: id = NR_sethostname; break;
    case ARM_settimeofday: id = NR_settimeofday; break;
    case ARM_swapon: id = NR_swapon; break;
    case ARM_reboot: id = NR_reboot; break;
    case ARM_syslog: id = NR_syslog; break;
    case ARM_vhangup: id = NR_vhangup; break;
    case ARM_swapoff: id = NR_swapoff; break;
    case ARM_setdomainname: id = NR_setdomainname; break;
    case ARM_init_module: id = NR_init_module; break;
    case ARM_delete_module: id = NR_delete_module; break;
    case ARM_quotactl: id = NR_quotactl; break;
    case ARM_personality: id = NR_personality; break;
    case ARM_msync: id = NR_msync; break;
    case ARM_mlock: id = NR_mlock; break;
    case ARM_munlock: id = NR_munlock; break;
    case ARM_mlockall: id = NR_mlockall; break;
    case ARM_munlockall: id = NR_munlockall; break;
    case ARM_sched_setparam: id = NR_sched_setparam; break;
    case ARM_sched_getparam: id = NR_sched_getparam; break;
    case ARM_sched_setscheduler: id = NR_sched_setscheduler; break;
    case ARM_sched_get_priority_max: id = NR_sched_get_priority_max; break;
    case ARM_sched_get_priority_min: id = NR_sched_get_priority_min; break;
    case ARM_rt_sigqueueinfo: id = NR_rt_sigqueueinfo; break;
    case ARM_pivot_root: id = NR_pivot_root; break;
    case ARM_mincore: id = NR_mincore; break;
    case ARM_sendfile64: id = NR_sendfile; break;
    case ARM_io_setup: id = NR_io_setup; break;
    case ARM_io_destroy: id = NR_io_destroy; break;
    case ARM_io_submit: id = NR_io_submit; break;
    case ARM_io_cancel: id = NR_io_cancel; break;
    case ARM_remap_file_pages: id = NR_remap_file_pages; break;
    case ARM_timer_create: id = NR_timer_create; break;
    case ARM_timer_getoverrun: id = NR_timer_getoverrun; break;
    case ARM_timer_delete: id = NR_timer_delete; break;
    case ARM_utimes: id = NR_lx_utimes; break;
    case ARM_futimesat: id = NR_lx_futimesat; break;
    case ARM_mq_open: id = NR_mq_open; break;
    case ARM_mq_unlink: id = NR_mq_unlink; break;
    case ARM_mq_notify: id = NR_mq_notify; break;
    case ARM_mq_getsetattr: id = NR_mq_getsetattr; break;
    case ARM_waitid: id = NR_waitid; break;
    case ARM_semget: id = NR_semget; break;
    case ARM_semctl: id = NR_semctl; break;
    case ARM_msgsnd: id = NR_msgsnd; break;
    case ARM_msgrcv: id = NR_msgrcv; break;
    case ARM_msgget: id = NR_msgget; break;
    case ARM_msgctl: id = NR_msgctl; break;
    case ARM_shmat: id = NR_shmat; break;
    case ARM_shmdt: id = NR_shmdt; break;
    case ARM_shmget: id = NR_shmget; break;
    case ARM_shmctl: id = NR_shmctl; break;
    case ARM_ioprio_set: id = NR_ioprio_set; break;
    case ARM_ioprio_get: id = NR_ioprio_get; break;
    case ARM_mbind: id = NR_mbind; break;
    case ARM_get_mempolicy: id = NR_get_mempolicy; break;
    case ARM_set_mempolicy: id = NR_set_mempolicy; break;
    case ARM_unshare: id = NR_unshare; break;
    case ARM_move_pages: id = NR_move_pages; break;
    case ARM_getcpu: id = NR_getcpu; break;
    case ARM_add_key: id = NR_add_key; break;
    case ARM_request_key: id = NR_request_key; break;
    case ARM_keyctl: id = NR_keyctl; break;
    case ARM_kexec_load: id = NR_kexec_load; break;
    case ARM_rt_tgsigqueueinfo: id = NR_rt_tgsigqueueinfo; break;
    case ARM_name_to_handle_at: id = NR_name_to_handle_at; break;
    case ARM_open_by_handle_at: id = NR_open_by_handle_at; break;
    case ARM_sendmmsg: id = NR_sendmmsg; break;
    case ARM_setns: id = NR_setns; break;
    case ARM_kcmp: id = NR_kcmp; break;
    case ARM_finit_module: id = NR_finit_module; break;
    case ARM_sched_setattr: id = NR_sched_setattr; break;
    case ARM_sched_getattr: id = NR_sched_getattr; break;
    case ARM_bpf: id = NR_bpf; break;
    case ARM_membarrier: id = NR_membarrier; break;
    case ARM_mlock2: id = NR_mlock2; break;
    case ARM_pkey_mprotect: id = NR_pkey_mprotect; break;
    case ARM_pkey_alloc: id = NR_pkey_alloc; break;
    case ARM_pkey_free: id = NR_pkey_free; break;
    case ARM_migrate_pages: id = NR_migrate_pages; break;
    case ARM_clock_settime64: id = NR_clock_settime; break;
    case ARM_clock_adjtime64: id = NR_clock_adjtime; break;
    case ARM_timer_gettime64: id = NR_timer_gettime; break;
    case ARM_timer_settime64: id = NR_timer_settime; break;
    case ARM_io_pgetevents_time64: id = NR_io_pgetevents; break;
    case ARM_recvmmsg_time64: id = NR_recvmmsg; break;
    case ARM_mq_timedsend_time64: id = NR_mq_timedsend; break;
    case ARM_mq_timedreceive_time64: id = NR_mq_timedreceive; break;
    case ARM_semtimedop_time64: id = NR_semtimedop; break;
    case ARM_sched_rr_get_interval_time64: id = NR_sched_rr_get_interval; break;
    case ARM_pidfd_send_signal: id = NR_pidfd_send_signal; break;
    case ARM_open_tree: id = NR_open_tree; break;
    case ARM_fsopen: id = NR_fsopen; break;
    case ARM_fsconfig: id = NR_fsconfig; break;
    case ARM_fsmount: id = NR_fsmount; break;
    case ARM_pidfd_open: id = NR_pidfd_open; break;
    case ARM_pidfd_getfd: id = NR_pidfd_getfd; break;
    case ARM_process_madvise: id = NR_process_madvise; break;
    case ARM_epoll_pwait2: id = NR_epoll_pwait2; break;
    case ARM_quotactl_fd: id = NR_quotactl_fd; break;
    case ARM_process_mrelease: id = NR_process_mrelease; break;
    case ARM_set_mempolicy_home_node: id = NR_set_mempolicy_home_node; break;
    case ARM_cachestat: id = NR_cachestat; break;
    case ARM_map_shadow_stack: id = NR_map_shadow_stack; break;
    case ARM_statmount: id = NR_statmount; break;
    case ARM_listmount: id = NR_listmount; break;
    case ARM_setxattrat: id = NR_setxattrat; break;
    case ARM_getxattrat: id = NR_getxattrat; break;
    case ARM_listxattrat: id = NR_listxattrat; break;
    case ARM_removexattrat: id = NR_removexattrat; break;
    case ARM_open_tree_attr: id = NR_open_tree_attr; break;
    case ARM_file_getattr: id = NR_file_getattr; break;
    case ARM_file_setattr: id = NR_file_setattr; break;
    case ARM_creat:
        id = NR_openat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = L_O_CREAT | L_O_WRONLY | L_O_TRUNC;
        b[3] = a[1];
        break;
    case ARM_mknod:
        id = NR_mknodat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = a[1];
        b[3] = a[2];
        break;
    case ARM_chown:
    case ARM_lchown:
        id = NR_fchownat;
        b[0] = cwd;
        b[1] = a[0];
        b[2] = uid16(a[1]);
        b[3] = uid16(a[2]);
        b[4] = nr == ARM_lchown ? L_AT_SYMLINK_NOFOLLOW : 0;
        break;
    case ARM_fchown:
        id = NR_fchown;
        b[1] = uid16(a[1]);
        b[2] = uid16(a[2]);
        break;
    case ARM_getpgrp:
        id = NR_getpgid;
        b[0] = 0;
        break;
    case ARM_setuid:
        return lx_i386_id16(c, mem, I386_setuid, a);
    case ARM_setgid:
        return lx_i386_id16(c, mem, I386_setgid, a);
    case ARM_setreuid:
        return lx_i386_id16(c, mem, I386_setreuid, a);
    case ARM_setregid:
        return lx_i386_id16(c, mem, I386_setregid, a);
    case ARM_setresuid:
        return lx_i386_id16(c, mem, I386_setresuid, a);
    case ARM_getresuid:
        return lx_i386_id16(c, mem, I386_getresuid, a);
    case ARM_setresgid:
        return lx_i386_id16(c, mem, I386_setresgid, a);
    case ARM_getresgid:
        return lx_i386_id16(c, mem, I386_getresgid, a);
    case ARM_getgroups:
        return lx_i386_id16(c, mem, I386_getgroups, a);
    case ARM_setgroups:
        return lx_i386_id16(c, mem, I386_setgroups, a);
    case ARM_setfsuid:
    case ARM_setfsgid: {
        int64_t r = lx_dispatch(c, mem, nr == ARM_setfsuid ? NR_setfsuid : NR_setfsgid, (uint64_t[6]){ uid16(a[0]), 0, 0, 0, 0, 0 });
        return r > 0xffff ? 65534 : r;
    }
    case ARM_sigaction:
        return lx_i386_sig(c, mem, I386_sigaction, a);
    case ARM_sigsuspend:
        return lx_i386_sig(c, mem, I386_sigsuspend, (uint64_t[6]){ 0, 0, a[0], 0, 0, 0 });
    case ARM_sigpending:
        return lx_i386_sig(c, mem, I386_sigpending, a);
    case ARM_sigprocmask:
        return lx_i386_sig(c, mem, I386_sigprocmask, a);
    case ARM_ustat: return lx_io_call(lx_fs_ustat, c, mem, a);
    case ARM_uselib: return lx_io_call(lx_fs_uselib, c, mem, a);
    case ARM_statfs: return lx_io_call(lx_fs_statfs32, c, mem, a);
    case ARM_fstatfs: return lx_io_call(lx_fs_fstatfs32, c, mem, a);
    case ARM_stat: return lx_io_call(lx_fs_stat32, c, mem, a);
    case ARM_lstat: return lx_io_call(lx_fs_lstat32, c, mem, a);
    case ARM_fstat: return lx_io_call(lx_fs_fstat32, c, mem, a);
    case ARM_sysfs: return lx_fs_sysfs(c, mem, a);
    case ARM_getdents: return lx_fs_getdents(c, mem, a);
    case ARM__newselect: return lx_io_call(lx_fs_select, c, mem, a);
    case ARM_adjtimex:
    case ARM_sched_rr_get_interval:
    case ARM_io_getevents:
    case ARM_timer_settime:
    case ARM_timer_gettime:
    case ARM_clock_settime:
    case ARM_mq_timedsend:
    case ARM_mq_timedreceive:
    case ARM_recvmmsg:
    case ARM_clock_adjtime:
    case ARM_io_pgetevents:
    case ARM_semtimedop:
        lx_ts32 = true;
        id = nr == ARM_adjtimex ? NR_adjtimex
            : nr == ARM_sched_rr_get_interval ? NR_sched_rr_get_interval
            : nr == ARM_io_getevents ? NR_io_getevents
            : nr == ARM_timer_settime ? NR_timer_settime
            : nr == ARM_timer_gettime ? NR_timer_gettime
            : nr == ARM_clock_settime ? NR_clock_settime
            : nr == ARM_mq_timedsend ? NR_mq_timedsend
            : nr == ARM_mq_timedreceive ? NR_mq_timedreceive
            : nr == ARM_recvmmsg ? NR_recvmmsg
            : nr == ARM_clock_adjtime ? NR_clock_adjtime
            : nr == ARM_io_pgetevents ? NR_io_pgetevents
            : NR_semtimedop;
        break;
    case ARM_semop:
        id = NR_semtimedop;
        b[3] = 0;
        break;
    case ARM_mseal: id = NR_mseal; break;
    case ARM_readahead:
        id = NR_readahead;
        b[1] = pair(a[2], a[3]);
        b[2] = a[4];
        break;
    case ARM_pciconfig_iobase: return -L_ENOSYS;
    case ARM_pciconfig_read: {
        const uint32_t denied = UINT32_MAX;
        if (a[3] == 1 || a[3] == 2 || a[3] == 4)
            (void)lx_put(a[4], &denied, (size_t)a[3]);
        return -L_EPERM;
    }
    case ARM_pciconfig_write: return -L_EPERM;
    case ARM_arm_fadvise64_64:
        id = NR_fadvise64;
        b[1] = pair(a[2], a[3]);
        b[2] = pair(a[4], a[5]);
        b[3] = a[1];
        break;
    case ARM_epoll_create:
        if ((int32_t)a[0] <= 0)
            return -L_EINVAL;
        id = NR_epoll_create1;
        b[0] = 0;
        break;
    case ARM_inotify_init:
        id = NR_inotify_init1;
        b[0] = 0;
        break;
    case ARM_signalfd:
        id = NR_signalfd4;
        b[0] = sx(a[0]);
        b[3] = 0;
        break;
    case ARM_signalfd4:
        id = NR_signalfd4;
        b[0] = sx(a[0]);
        break;
    case ARM_eventfd:
        id = NR_eventfd2;
        b[1] = 0;
        break;
    case ARM_move_mount:
        id = NR_move_mount;
        b[0] = sx(a[0]);
        b[2] = sx(a[2]);
        break;
    case ARM_fspick:
        id = NR_fspick;
        b[0] = sx(a[0]);
        break;
    case ARM_mount_setattr:
        id = NR_mount_setattr;
        b[0] = sx(a[0]);
        break;
    case ARM_perf_event_open: id = NR_perf_event_open; break;
    case ARM_fanotify_init: id = NR_fanotify_init; break;
    case ARM_fanotify_mark: id = NR_fanotify_mark; break;
    case ARM_process_vm_readv: id = NR_process_vm_readv; break;
    case ARM_process_vm_writev: id = NR_process_vm_writev; break;
    case ARM_userfaultfd: id = NR_userfaultfd; break;
    case ARM_kexec_file_load: id = NR_kexec_file_load; break;
    case ARM_io_uring_setup: id = NR_io_uring_setup; break;
    case ARM_io_uring_enter: id = NR_io_uring_enter; break;
    case ARM_io_uring_register: id = NR_io_uring_register; break;
    case ARM_landlock_create_ruleset: id = NR_landlock_create_ruleset; break;
    case ARM_landlock_add_rule: id = NR_landlock_add_rule; break;
    case ARM_landlock_restrict_self: id = NR_landlock_restrict_self; break;
    case ARM_lsm_get_self_attr: id = NR_lsm_get_self_attr; break;
    case ARM_lsm_set_self_attr: id = NR_lsm_set_self_attr; break;
    case ARM_lsm_list_modules: id = NR_lsm_list_modules; break;
    case ARM_usr26:
    case ARM_usr32: {
        int64_t tid = lx_dispatch(c, mem, NR_gettid, b);
        lx_dispatch(c, mem, NR_tkill, (uint64_t[6]){ (uint64_t)tid, L_SIGILL, 0, 0, 0, 0 });
        return 0;
    }
    case ARM_breakpoint: {
        int64_t tid = lx_dispatch(c, mem, NR_gettid, b);
        return lx_dispatch(c, mem, NR_tkill, (uint64_t[6]){ (uint64_t)tid, L_SIGTRAP, 0, 0, 0, 0 });
    }
    case ARM_cacheflush: return 0;
    case ARM_set_tls:
        thread_of(c)->tls = (uint32_t)a[0];
        return 0;
    case ARM_get_tls: return thread_of(c)->tls;
    default: break;
    }
    /// coverage:end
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
