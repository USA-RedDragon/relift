#include "abi_mips.h"
#include "abi_mips_linux.h"
#include "arch.h"
#include "gorder.h"

#ifndef RL_LINUX_MIPS_BIG
#define RL_LINUX_MIPS_BIG 0
#endif

#if RL_LINUX_MIPS_BIG
#define MIPS_NAME "mips"
#else
#define MIPS_NAME "mipsel"
#endif

const char lx_arch_name[] = MIPS_NAME;
const char lx_arch_platform[] = MIPS_NAME;
const unsigned lx_arch_word = 4;
const bool lx_arch_big = RL_LINUX_MIPS_BIG != 0;

static bool trampoline;
static const rl_guest_desc linux_guest = {
    .name = "linux",
    .page_size = L_PAGE,
    .address_bits = 32,
    .tick_hz = 1000000000,
};
static const rl_cpu_desc cpu = {
    .name = MIPS_NAME,
    .ctx_size = sizeof(rl_ctx),
    .ctx_align = _Alignof(rl_ctx),
    .common_offset = offsetof(rl_ctx, pend),
    .code_shift = 2,
};

void rl_mips_set_trampoline(void) { trampoline = true; }
bool lx_arch_trampoline(void) { return trampoline; }
int lx_arch_core_init(void) { return rl_core_init(&linux_guest, &cpu); }
int lx_arch_vm_init(rl_vm *vm) { return rl_vm_init_size(vm, UINT64_C(1) << 32, 0); }
void lx_arch_install_hooks(void) {}

uint64_t rl_dispatch_miss(rl_ctx *c, uint8_t *mem)
{
    rl_miss_info m = rl_core_miss_classify(c, c->pc, RL_HOST_RETURN_ADDRESS());
    rl_fn f = rl_core_miss_load(c, &m, 0);
    if (f)
        RL_MUSTTAIL return f(c, mem);
    return rl_core_miss_at(c, mem, &m);
}

uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem)
{
    bool call = c->pend.code == RL_CALL_MARK;
    rl_miss_info m = { c->pc, c->pend.pc, call ? RL_MISS_CALL : RL_MISS_JUMP, 0 };
    c->pend.code = 0;
    c->pend.pc = 0;
    rl_fn f = rl_core_miss_load(c, &m, 0);
    if (f)
        RL_MUSTTAIL return f(c, mem);
    return rl_core_miss_at(c, mem, &m);
}

uint64_t rl_rtcode_enter(rl_ctx *c, uint8_t *mem) { return rl_dispatch_miss(c, mem); }

uint64_t rl_mips_ret_elsewhere(rl_ctx *c, uint64_t to, uint64_t pc)
{
    if (to != RL_PENDING || c->pend.kind == RL_PEND_NONE) {
        c->pc = pc;
        c->pend = (rl_pending){ .pc = to, .sp = RL_SP_NONE, .kind = RL_PEND_REDIRECT };
    }
    return RL_PENDING;
}

int rl_mips_fault(rl_ctx *c, uint8_t *mem, uint32_t cause, uint64_t pc, uint64_t insn)
{
    (void)mem;
    if ((cause & ~UINT32_C(0x100)) == UINT32_C(0x100c))
        return rl_guest_stop_at(c, "MIPS32 integer overflow", pc, "MIPS32r2 signed integer overflow (word 0x%08llx)", (unsigned long long)insn);
    return rl_guest_stop_at(c, "MIPS32 trap", pc, "unsupported MIPS32 exception %u (word 0x%08llx)", cause, (unsigned long long)insn);
}

int rl_mips_division_by_zero(rl_ctx *c, uint64_t pc)
{
    return rl_guest_stop_at(c, "MIPS32 division", pc, "MIPS32r2 divide by zero is outside the userspace profile");
}

int rl_mips_undefined(rl_ctx *c, uint8_t *mem, uint64_t pc, uint64_t insn)
{
    (void)mem;
    return rl_guest_stop_at(c, "MIPS32 instruction", pc, "unsupported MIPS32 instruction (word 0x%08llx)", (unsigned long long)insn);
}

int rl_mips_trap(rl_ctx *c, uint8_t *mem, uint32_t cause)
{
    if (cause != 0)
        return rl_mips_fault(c, mem, cause, c->pc, 0);
    return lx_syscall_entry(c, mem);
}

void lx_arch_sys_args(const rl_ctx *c, uint32_t *nr, uint64_t a[6])
{
    *nr = c->r[2];
    for (unsigned i = 0; i < 4; ++i)
        a[i] = c->r[4 + i];
    a[4] = a[5] = 0;
}

static uint32_t o32_errno(uint32_t e)
{
    if (e >= L_ENOTSOCK && e <= L_ENOPROTOOPT)
        return e + 7;
    if (e >= L_EPROTONOSUPPORT && e <= L_ENOTCONN)
        return e + 27;
    if (e >= L_ESHUTDOWN && e <= L_EINPROGRESS)
        return e + 35;
    switch (e) {
    case L_EDEADLK: return 45;
    case L_ENAMETOOLONG: return 78;
    case L_ENOSYS: return LX_MIPS_ENOSYS;
    case L_ENOTEMPTY: return 93;
    case L_ELOOP: return 90;
    case L_EOVERFLOW: return 79;
    default: return e;
    }
}

void lx_arch_sys_result(rl_ctx *c, int64_t r)
{
    lx_mips_result result = r < 0 ? lx_mips_error(o32_errno((uint32_t)-r)) : lx_mips_success((uint64_t)r);
    c->r[2] = (uint32_t)result.v0;
    c->r[7] = (uint32_t)result.a3;
}

void lx_arch_sys_restart(rl_ctx *c, uint32_t nr, const uint64_t a[6])
{
    c->r[2] = nr;
    for (unsigned i = 0; i < 4; ++i)
        c->r[4 + i] = (uint32_t)a[i];
}
void lx_arch_sys_begin(rl_ctx *c) { (void)c; }

static int64_t sys_fstat64(rl_ctx *c, uint8_t *mem, const uint64_t a[6])
{
    (void)c;
    (void)mem;
    l_stat st;
    int64_t rc = lx_fstat((int)a[0], &st);
    if (rc < 0)
        return rc;
    lx_mips_stat64 value = {
        .dev = (uint32_t)st.st_dev, .ino = st.st_ino, .mode = st.st_mode,
        .nlink = st.st_nlink, .uid = st.st_uid, .gid = st.st_gid,
        .rdev = (uint32_t)st.st_rdev, .size = (uint64_t)st.st_size,
        .atime = (uint32_t)st.st_atime_sec, .atime_ns = (uint32_t)st.st_atime_ns,
        .mtime = (uint32_t)st.st_mtime_sec, .mtime_ns = (uint32_t)st.st_mtime_ns,
        .ctime = (uint32_t)st.st_ctime_sec, .ctime_ns = (uint32_t)st.st_ctime_ns,
        .blksize = (uint32_t)st.st_blksize, .blocks = (uint64_t)st.st_blocks,
    };
    uint8_t out[LX_MIPS_STAT64_BYTES];
    lx_mips_pack_stat64(out, &value, lx_arch_big);
    return lx_put(a[1], out, sizeof out) ? 0 : -L_EFAULT;
}

int64_t lx_arch_syscall(rl_ctx *c, uint8_t *mem, uint32_t nr, const uint64_t a[6])
{
    if (nr == LX_MIPS_O32_SET_THREAD_AREA) {
        c->userlocal = (uint32_t)a[0];
        return 0;
    }
    const char *name = "unknown";
    switch (lx_mips_call_id(LX_MIPS_O32, nr)) {
    case LX_MIPS_WRITE: return lx_dispatch(c, mem, NR_write, a);
    case LX_MIPS_EXIT: return lx_dispatch(c, mem, NR_exit, a);
    case LX_MIPS_EXIT_GROUP: return lx_dispatch(c, mem, NR_exit_group, a);
    case LX_MIPS_READ: name = "read"; break;
    case LX_MIPS_FSTAT64_LAYOUT: return lx_io_call(sys_fstat64, c, mem, a);
    case LX_MIPS_UNMAPPED: break;
    }
    rl_guest_stop_at(c, "MIPS o32 syscall", c->pc - 4, "unsupported MIPS o32 syscall %u (%s)", nr, name);
    return LX_PENDING;
}

bool lx_arch_traces_path(uint32_t nr) { (void)nr; return false; }
uint64_t lx_arch_trap_bias(void) { return 0; }
uint64_t lx_arch_sp(const rl_ctx *c) { return c->r[29]; }
void lx_arch_set_sp(rl_ctx *c, uint64_t sp) { c->r[29] = (uint32_t)sp; }
uint64_t lx_arch_pc(const rl_ctx *c) { return c->pc; }
void lx_arch_set_pc(rl_ctx *c, uint64_t pc) { c->pc = pc; }
uint64_t lx_arch_after_trap(const rl_ctx *c) { return c->pc; }

size_t lx_arch_aux_extra(const rl_linux_program *p, uint64_t (*out)[2])
{
    out[0][0] = L_AT_HWCAP;
    out[0][1] = p->hwcap;
    return 1;
}

int lx_arch_map_extra(void) { return 0; }
uint64_t lx_arch_space_top(const rl_vm *vm) { return vm->size; }
uint64_t lx_arch_frame_bytes(void) { return 0; }
uint64_t lx_arch_frame_place(uint64_t sp) { return sp; }

int lx_arch_frame_build(rl_ctx *c, uint8_t *mem, uint64_t frame, int sig, const lx_pending_sig *p, const lx_sigaction *act, uint64_t resume)
{
    (void)c; (void)mem; (void)frame; (void)sig; (void)p; (void)act; (void)resume;
    return -1;
}

uint64_t lx_arch_frame_restore(rl_ctx *c, uint8_t *mem, uint64_t frame, uint64_t *mask)
{
    (void)mem; (void)frame;
    *mask = 0;
    rl_guest_stop_at(c, "MIPS o32 signal", c->pc, "unsupported MIPS o32 signal frame restore");
    return c->pc;
}

void lx_arch_redirect(rl_ctx *c, uint64_t resume) { c->pc = resume; }
int lx_arch_clone_regs(rl_ctx *n, const rl_ctx *c, uint64_t flags, const uint64_t a[6])
{
    (void)n; (void)c; (void)flags; (void)a;
    return -L_ENOSYS;
}
unsigned lx_arch_clone_ctid_arg(void) { return 4; }
int lx_arch_fork_regs(rl_ctx *c, uint64_t flags, const uint64_t a[6])
{
    (void)c; (void)flags; (void)a;
    return -L_ENOSYS;
}
bool lx_arch_has_guarded_pages(const rl_linux_program *p) { (void)p; return false; }
void lx_arch_set_guarded(uint64_t addr, uint64_t size, bool on) { (void)addr; (void)size; (void)on; }
void lx_arch_copy_guarded(uint64_t dst, uint64_t src, uint64_t size) { (void)dst; (void)src; (void)size; }
void lx_arch_start_regs(rl_ctx *c, uint64_t sp, uint64_t entry)
{
    lx_arch_set_sp(c, sp);
    c->pc = entry;
    c->userlocal = 0;
}

static int run(rl_ctx *c, uint8_t *mem, uint64_t pc, uint64_t ret)
{
    while (pc != ret) {
        pc = rl_indirect(c, pc)(c, mem);
        if (pc != RL_PENDING || c->pend.kind == RL_PEND_NONE)
            continue;
        if (c->pend.kind != RL_PEND_REDIRECT)
            return RL_PENDING;
        pc = c->pend.pc;
        c->pend.kind = RL_PEND_NONE;
    }
    return RL_OK;
}

int lx_arch_call_guest(rl_ctx *c, uint8_t *mem, uint64_t entry)
{
    int rc = run(c, mem, entry, c->r[31]);
    if (rc == RL_PENDING && c->pend.kind == RL_PEND_RETURN) {
        c->pend.kind = RL_PEND_NONE;
        return RL_OK;
    }
    return rc;
}
int lx_arch_start_guest(rl_ctx *c, uint8_t *mem, uint64_t entry) { return run(c, mem, entry, UINT64_MAX); }
const struct rl_gdb_cpu *lx_arch_gdb(void) { return NULL; }
int64_t lx_arch_prctl(uint32_t option, const uint64_t a[6]) { (void)option; (void)a; return -L_EINVAL; }
uint64_t lx_arch_untag(uint64_t a) { return a; }
void lx_arch_untag_as(const lx_px *px) { (void)px; }
void lx_arch_untag_args(uint32_t nr, uint64_t a[6]) { (void)nr; (void)a; }
