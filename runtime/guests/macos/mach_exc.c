/**
 * @file mach_exc.c
 * @brief Mach exceptions for the faults relift traps in guest code, as xnu-12377's exception_triage and
 * exception_deliver (osfmk/kern/exception.c) and ux_exception (bsd/uxkern/ux_exception.c) raise them: the thread's
 * exception port for the type, then the task's, each sent the exc.defs or mach_exc.defs upcall its behavior names
 * (exception_raise 2401, _state 2402, _state_identity 2403; with MACH_EXCEPTION_CODES 2405 to 2407, the protected
 * identity forms 2408 and 2410) while the faulting thread waits for the reply on a send-once right. KERN_SUCCESS
 * resumes the thread where its state now says (a state reply's new state is applied first); any other answer, a
 * destroyed reply right or a dead port goes on to the next level. When no level takes it, the host level's handler
 * turns it into the BSD signal, delivered to the program's handler with the Mac's si_code and si_addr. Measured on the
 * Mac (oracle exc1.c on Mac14,3, macOS 26.4.1, arm64 and x86_64 under Rosetta).
 *
 * A fault with no handler of either kind stays the stop report it always was, ending the process (the Mac ends it by
 * the signal; with the signal blocked or ignored it re-runs the fault for ever).
 *
 * A memory fault of lifted code is a host fault at a host pc in a lifted function (oracle exc2.c). The fault hook takes
 * it out of the signal handler to mac_exc_run, the thread's run loop, where it is EXC_BAD_ACCESS: code
 * KERN_INVALID_ADDRESS (1) for an unmapped address, KERN_PROTECTION_FAILURE (2) for one mapped without the access, the
 * guest address as subcode, then SIGSEGV or SIGBUS with the Mac's si_code. The address and the access are exact; the
 * registers are those the lifted code last stored (at its last call or boundary), and the pc is the first guest address
 * of the lifted piece that faulted, not the faulting instruction's: a handler that resumes there unmoved would replay
 * the piece, so that is a stop report.
 *
 * EXC_GUARD (mac_exc_guard) goes the same way from the traps that find a guard violation, whatever the handler says the
 * process ends. EXC_CRASH goes only to a port another process holds (oracle exc3.c), which a relift process has none
 * of; EXC_RESOURCE limits are not measured.
 */
#include "crash.h"
#include "mac_priv.h"
#include "mach_ipc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(RL_MAC_X64)
#include "x64.h"
#endif

enum {
    KERN_SUCCESS = 0,
    KERN_FAILURE = 5,
    MIG_TYPE_ERROR = -300,
    BEHAVIOR_CODES = (int32_t)0x80000000,
    BEHAVIOR_KIND = 0x1fffffff,
    EXC_DEFAULT = 1,
    EXC_STATE = 2,
    EXC_STATE_IDENTITY = 3,
    EXC_IDENTITY_PROTECTED = 4,
    EXC_STATE_IDENTITY_PROTECTED = 5,
    STATE_WORDS = 1296,
    BODY_MAX = 64 + 4 * STATE_WORDS,
    EXC_BAD_ACCESS = 1,
    EXC_BAD_INSTRUCTION = 2,
    EXC_ARITHMETIC = 3,
    EXC_BREAKPOINT = 6,
    EXC_GUARD = 12,
    KERN_INVALID_ADDRESS = 1,
    KERN_PROTECTION_FAILURE = 2,
    MAC_SIGSEGV = 11,
    MAC_SIGILL = 4,
    MAC_SIGTRAP = 5,
    MAC_SIGFPE = 8,
    MAC_SIGBUS = 10,
};

static void put32(uint8_t *b, uint32_t *at, uint32_t v)
{
    memcpy(b + *at, &v, 4);
    *at += 4;
}

static void put64(uint8_t *b, uint32_t *at, uint64_t v)
{
    memcpy(b + *at, &v, 8);
    *at += 8;
}

static uint32_t get32(const uint8_t *b, uint32_t at)
{
    uint32_t v;
    memcpy(&v, b + at, 4);
    return v;
}

static int redirect(rl_ctx *c, uint64_t pc)
{
    rl_ctx_common *k = rl_common(c);
    k->pend.pc = pc;
    k->pend.sp = RL_SP_NONE;
    k->pend.kind = RL_PEND_REDIRECT;
    k->pend.code = 0;
    return RL_PENDING;
}

#if defined(RL_MAC_X64)
enum { EXC_STATE_FLAVOR = 6, EXC_STATE_FLAVOR2 = 6 };
#else
enum { EXC_STATE_FLAVOR = 7, EXC_STATE_FLAVOR2 = 10 };
#endif

/** @brief The exception state flavor of f, 4 words, as the message carries it: arm64 far, esr and 0 (exception state
 * 64 and its second version); x86_64 the trap number and CPU 0, the error code, the fault address. */
static void exc_state_of(const mac_fault *f, uint32_t *w)
{
#if defined(RL_MAC_X64)
    w[0] = f->esr & 0xffffu;
    w[1] = f->err;
#else
    w[0] = (uint32_t)f->fault_addr;
    w[1] = (uint32_t)(f->fault_addr >> 32);
    w[2] = f->esr;
    w[3] = 0;
    return;
#endif
    w[2] = (uint32_t)f->fault_addr;
    w[3] = (uint32_t)(f->fault_addr >> 32);
}

/**
 * @brief exception_deliver at one level: the upcall behavior names, sent to port (consumed) for exception type with
 * code[2] and the exception state of f. The handler's return code, or KERN_FAILURE when it cannot be sent. Under
 * Rosetta a dead port at a level ends the process (oracle exc1x.out: Rosetta prints its error and aborts). A reply's
 * exception state is taken and dropped, as the Mac does.
 */
static int32_t deliver(rl_ctx *c, mac_right port, int32_t behavior, int32_t flavor, int type, const int64_t code[2],
                       const mac_fault *f)
{
    if (!mac_ipc_right_live(port)) {
        mac_ipc_right_drop(port);
#if defined(RL_MAC_X64)
        if (port.port) {
            fprintf(stderr, "rosetta error: failed to send exception: 0x10000003(268435459)\n");
            mac_die_by_signal(MAC_SIGABRT);
        }
#endif
        return KERN_FAILURE;
    }
    int32_t kind = behavior & BEHAVIOR_KIND;
    bool code64 = (behavior & BEHAVIOR_CODES) || kind >= EXC_IDENTITY_PROTECTED;
    bool state = kind == EXC_STATE || kind == EXC_STATE_IDENTITY || kind == EXC_STATE_IDENTITY_PROTECTED;
    int32_t id = kind == EXC_IDENTITY_PROTECTED         ? 2408
                 : kind == EXC_STATE_IDENTITY_PROTECTED ? 2410
                                                        : 2400 + kind + (code64 ? 4 : 0);
    uint8_t *body = calloc(2, BODY_MAX), *reply = body + BODY_MAX;
    uint32_t at = 0, n = 0;
    uint32_t *old = calloc(STATE_WORDS, 4);
    if (!body || !old || (state && mac_thread_exc_state(c, false, flavor, old, &n) != KERN_SUCCESS)) {
        free(body);
        free(old);
        mac_ipc_right_drop(port);
        return KERN_FAILURE;
    }
    if (state && (flavor == EXC_STATE_FLAVOR || flavor == EXC_STATE_FLAVOR2) && n == 4)
        exc_state_of(f, old);
    mac_right ports[2] = { { 0, 0 }, { 0, 0 } };
    uint32_t nports = 0;
    uint64_t tid = 0;
    if (kind == EXC_DEFAULT || kind == EXC_STATE_IDENTITY) {
        ports[0] = mac_thread_self_port(&tid);
        ports[1] = mac_ipc_kernel_find(MAC_KO_TASK, 0);
        nports = 2;
    } else if (kind >= EXC_IDENTITY_PROTECTED) {
        mac_ipc_right_drop(mac_thread_self_port(&tid));
        ports[0] = mac_task_id_token();
        nports = 1;
    }
    put32(body, &at, 0);
    put32(body, &at, 1);
    if (kind >= EXC_IDENTITY_PROTECTED)
        put64(body, &at, tid);
    put32(body, &at, (uint32_t)type);
    put32(body, &at, 2);
    for (int i = 0; i < 2; i++) {
        if (code64)
            put64(body, &at, (uint64_t)code[i]);
        else
            put32(body, &at, (uint32_t)code[i]);
    }
    if (state) {
        put32(body, &at, (uint32_t)flavor);
        put32(body, &at, n);
        memcpy(body + at, old, 4 * n);
        at += 4 * n;
    }
    uint32_t rlen = 0;
    int32_t kr = mac_ipc_kernel_rpc(port, id, ports, nports, body, at, reply, BODY_MAX, &rlen);
    if (!kr && (rlen < 12 || rlen > BODY_MAX))
        kr = MIG_TYPE_ERROR;
    if (!kr)
        kr = (int32_t)get32(reply, 8);
    if (!kr && state) {
        uint32_t cnt = rlen >= 20 ? get32(reply, 16) : 0;
        if (rlen < 20 || cnt > STATE_WORDS || rlen != 20 + 4 * cnt) {
            kr = MIG_TYPE_ERROR;
        } else {
            memcpy(old, reply + 20, 4 * cnt);
            int32_t fl = (int32_t)get32(reply, 12);
            bool exc = (fl == EXC_STATE_FLAVOR || fl == EXC_STATE_FLAVOR2) && cnt == 4;
            kr = exc ? KERN_SUCCESS : mac_thread_exc_state(c, true, fl, old, &cnt);
        }
    }
    free(body);
    free(old);
    return kr;
}

int mac_exc_raise(rl_ctx *c, int type, int64_t code, int64_t subcode, const mac_fault *f)
{
    const int64_t codes[2] = { code, subcode };
    mac_right port;
    int32_t behavior = 0, flavor = 0;
    bool th = mac_thread_exc_action(type, &port, &behavior, &flavor);
    mac_thread_enter(c, f->pc);
    int32_t kr = th ? deliver(c, port, behavior, flavor, type, codes, f) : KERN_FAILURE;
    if (kr != KERN_SUCCESS && mac_task_exc_action(type, &port, &behavior, &flavor))
        kr = deliver(c, port, behavior, flavor, type, codes, f);
    uint64_t at = f->pc;
    bool moved = false;
    int rc = mac_thread_point(c, &at, &moved);
    if (rc != RL_OK)
        return rc;
    if (kr == KERN_SUCCESS) {
        if (rl_cfg()->trace_os)
            rl_log(RL_LOG_INFO, "macos", "exception %d (0x%llx 0x%llx) handled, resuming 0x%llx", type,
                   (unsigned long long)code, (unsigned long long)subcode, (unsigned long long)at);
        rc = mac_signal_check(c, at);
        return rc == RL_OK ? redirect(c, at) : rc;
    }
    mac_fault g = *f;
    g.pc = at;
    rc = mac_signal_fault(c, &g);
    if (rc < 0)
        return -1;
    return rc == RL_OK ? redirect(c, at) : rc;
}

void mac_exc_guard(uint64_t code, uint64_t subcode)
{
    struct rl_thread *t = rl_thread_current();
    if (!t || !t->ctx)
        return;
    rl_ctx *c = t->ctx;
    const int64_t codes[2] = { (int64_t)code, (int64_t)subcode };
    const mac_fault f = { .pc = c->pc };
    mac_right port;
    int32_t behavior = 0, flavor = 0;
    if (rl_cfg()->trace_os)
        rl_log(RL_LOG_INFO, "macos", "EXC_GUARD 0x%llx 0x%llx: the Mac kills the process after it", (unsigned long long)code,
               (unsigned long long)subcode);
    bool th = mac_thread_exc_action(EXC_GUARD, &port, &behavior, &flavor);
    int32_t kr = th ? deliver(c, port, behavior, flavor, EXC_GUARD, codes, &f) : KERN_FAILURE;
    if (kr != KERN_SUCCESS && mac_task_exc_action(EXC_GUARD, &port, &behavior, &flavor))
        (void)deliver(c, port, behavior, flavor, EXC_GUARD, codes, &f);
}

/** @brief The catch of the calling thread's mac_exc_run, which the fault hook jumps to; NULL outside lifted code. */
static _Thread_local rl_fault_catch *t_run;
/** @brief The first guest address of the lifted piece the hook took the calling thread's fault in. */
static _Thread_local uint64_t t_fault_pc;
/** @brief The signal frame and pc of the last memory fault given to a signal handler, so sigreturn can tell a retry. */
static _Thread_local uint64_t t_retry_uc, t_retry_pc;

/**
 * @brief The host fault hook: a load or store of lifted code (its host pc in a registered lifted-code section) on guest
 * memory, while the thread runs under mac_exc_run, leaves the signal handler for mac_exc_run's catch. Everything else
 * (the runtime's own accesses, fetches) goes on to the other hooks and the crash report.
 */
static bool mem_hook(const rl_fault *f)
{
    rl_fault_catch *k = t_run;
    rl_fn_hit hit;
    if (!k || !f->in_guest || f->access == RL_FAULT_ACCESS_EXEC || !f->host_pc || !rl_fn_find_host(f->host_pc, &hit) ||
        !hit.exact)
        return false;
    t_run = NULL;
    k->fault = *f;
    k->fault.host_ctx = NULL;
    t_fault_pc = hit.fn->guest_addr;
    RL_FAULT_LONGJMP(k->jb, 1);
}

/**
 * @brief A memory fault of lifted code as EXC_BAD_ACCESS (oracle exc2.c): KERN_INVALID_ADDRESS (1) where nothing is
 * mapped, SIGSEGV SEGV_ACCERR on arm64 and SEGV_MAPERR under Rosetta; KERN_PROTECTION_FAILURE (2) where the mapping
 * lacks the access, SIGBUS BUS_ADRALN on arm64 and BUS_ADRERR under Rosetta; the address as subcode and si_addr. arm64
 * syndrome: a data abort from EL0, write bit for a store, translation fault at level 3 (level 2 below 4 GiB, the page
 * zero the Mac leaves unmapped); x86_64: trap 14 with error code 4, plus 2 for a write. The pc is fpc, the first guest
 * address of the lifted piece that faulted. The run's next pc in *pc, or a status that ends it.
 */
static int memory_fault(rl_ctx *c, const rl_fault *hf, uint64_t fpc, uint64_t *pc)
{
    uint64_t a = hf->guest_addr;
    bool write = hf->access == RL_FAULT_ACCESS_WRITE;
    rl_vm_block b = rl_vm_query(&mac.vm, a);
    bool mapped = b.tag || b.perm;
    if (mapped && (b.perm & (write ? RL_VM_W : RL_VM_R)))
        return rl_guest_stop_at(c, "memory fault", fpc,
                                "a %s of guest address 0x%llx in lifted code faulted on the host though the guest maps "
                                "it with that access",
                                write ? "store" : "load", (unsigned long long)a);
    mac_fault f = { .addr = a, .pc = fpc, .fault_addr = a };
#if defined(RL_MAC_X64)
    f.sig = mapped ? MAC_SIGBUS : MAC_SIGSEGV;
    f.code = mapped ? 2 : 1;
    f.esr = 14;
    f.err = write ? 6u : 4u;
#else
    f.sig = mapped ? MAC_SIGBUS : MAC_SIGSEGV;
    f.code = mapped ? 1 : 2;
    f.esr = (a >> 32 ? 0x92000007u : 0x92000006u) | (write ? 0x40u : 0u);
#endif
    if (rl_cfg()->trace_os)
        rl_log(RL_LOG_INFO, "macos", "memory fault: %s of 0x%llx in the lifted piece at 0x%llx%s", write ? "store" : "load",
               (unsigned long long)a, (unsigned long long)fpc, hf->guard_slot ? " (address known modulo its slot)" : "");
    int rc = mac_exc_raise(c, EXC_BAD_ACCESS, mapped ? KERN_PROTECTION_FAILURE : KERN_INVALID_ADDRESS, (int64_t)a, &f);
    if (rc < 0)
        return rl_guest_stop_at(c, "memory fault", fpc, "a %s of guest address 0x%llx faulted (%s) and no handler took it",
                                write ? "store" : "load", (unsigned long long)a, mapped ? "protection" : "unmapped");
    rl_pending *p = &rl_common(c)->pend;
    if (rc != RL_PENDING || p->kind != RL_PEND_REDIRECT)
        return rc;
    if (p->pc == fpc)
        return rl_guest_stop_at(c, "memory fault", fpc,
                                "a handler resumed the %s of guest address 0x%llx in place; relift knows only the lifted "
                                "piece it faulted in (from 0x%llx), not the instruction, so it cannot run it again",
                                write ? "store" : "load", (unsigned long long)a, (unsigned long long)fpc);
    if (mac.sigframe.owner == c) {
        t_retry_uc = mac.sigframe.ucontext;
        t_retry_pc = fpc;
    }
    *pc = p->pc;
    p->kind = RL_PEND_NONE;
    return RL_OK;
}

bool mac_exc_retry(rl_ctx *c, uint64_t uc, uint64_t pc)
{
    if (!uc || uc != t_retry_uc)
        return false;
    uint64_t fpc = t_retry_pc;
    t_retry_uc = t_retry_pc = 0;
    if (pc != fpc)
        return false;
    rl_guest_stop_at(c, "memory fault", fpc,
                     "a signal handler returned to the memory fault in the lifted piece at 0x%llx; relift knows only "
                     "the piece, not the instruction, so it cannot run it again",
                     (unsigned long long)fpc);
    return true;
}

int mac_exc_run(rl_ctx *c, uint64_t pc, int (*run)(rl_ctx *c, uint64_t pc))
{
#if defined(RL_MAC_X64)
    uint64_t ra = c->entry_ra, set = c->entry_set, floor = c->host_floor;
#else
    uint64_t ra = c->x[30], outer_ra = c->entry_ra;
    uint32_t set = c->entry_set, fpcr_mode = rl_arm64_host_enter();
    rl_arm64_host_leave(fpcr_mode);
#endif
    volatile uint64_t at = pc;
    volatile bool first = true;
    for (;;) {
        rl_fault_catch k;
        rl_fault_catch *prev = t_run;
        memset(&k.fault, 0, sizeof k.fault);
        if (RL_FAULT_SETJMP(k.jb) == 0) {
            t_run = &k;
            int rc;
            if (first)
                rc = run(c, at);
            else
#if defined(RL_MAC_X64)
                rc = rl_x64_start_guest(c, mac.vm.base, at);
#else
                rc = rl_arm64_call_guest_to(c, mac.vm.base, at, ra);
#endif
            t_run = prev;
            return rc;
        }
        t_run = prev;
        first = false;
#if defined(RL_MAC_X64)
        c->entry_ra = ra;
        c->entry_set = set;
        c->host_floor = floor;
#else
        rl_arm64_host_leave(fpcr_mode);
        c->entry_ra = outer_ra;
        c->entry_set = set;
#endif
        uint64_t next = 0;
        int rc = memory_fault(c, &k.fault, t_fault_pc, &next);
        if (rc != RL_OK)
            return rc;
        at = next;
    }
}

#if defined(RL_MAC_X64)

int mac_x64_fault(rl_ctx *c, uint32_t vector, bool soft)
{
    mac_fault f = { .addr = c->pc, .pc = c->pc, .esr = vector };
    if (soft && vector == 3) {
        f.sig = MAC_SIGTRAP;
        f.code = 1;
        return mac_exc_raise(c, EXC_BREAKPOINT, 2, 0, &f);
    }
    if (soft)
        return -1;
    if (vector == 6) {
        f.sig = MAC_SIGILL;
        f.code = 1;
        return mac_exc_raise(c, EXC_BAD_INSTRUCTION, 1, 0, &f);
    }
    if (vector == 0) {
        f.sig = MAC_SIGFPE;
        f.code = 7;
        return mac_exc_raise(c, EXC_ARITHMETIC, 1, 0, &f);
    }
    return -1;
}

#else

int mac_breakpoint(rl_ctx *c, uint32_t imm)
{
    mac_fault f = { .sig = MAC_SIGTRAP, .code = 0, .addr = c->pc, .pc = c->pc, .esr = 0xf2000000u | imm };
    return mac_exc_raise(c, EXC_BREAKPOINT, 1, (int64_t)c->pc, &f);
}

/** @brief The address a misaligned atomic, ordered or exclusive access went to: its base register, plus the signed
 * 9-bit offset of LDAPUR and STLUR. */
static uint64_t align_address(const rl_ctx *c, uint32_t insn)
{
    uint32_t rn = insn >> 5 & 31u;
    uint64_t a = rn == 31 ? c->sp : c->x[rn];
    if ((insn & 0x3f200c00u) == 0x19000000u)
        a += (uint64_t)((int64_t)((int32_t)(insn << 11) >> 23));
    return a;
}

/** @brief Whether the access only writes, the syndrome's WnR: a store exclusive or release (L clear), or an STLUR. */
static bool align_write(uint32_t insn)
{
    if ((insn & 0x3f000000u) == 0x08000000u)
        return !(insn >> 22 & 1u);
    if ((insn & 0x3f200c00u) == 0x19000000u)
        return (insn >> 22 & 3u) == 0;
    return false;
}

/**
 * @brief The fault hook: UDF #imm (the permanently undefined encoding) is EXC_BAD_INSTRUCTION with code
 * EXC_ARM_UNDEFINED and the instruction word, SIGILL ILL_ILLTRP; a misaligned atomic, ordered or exclusive access is
 * EXC_BAD_ACCESS with code EXC_ARM_DA_ALIGN (0x101) and the address, SIGBUS BUS_ADRALN. Any other undefined word is
 * one relift could not lift, which the Mac would run: it stays a stop report.
 */
static int fault_hook(rl_ctx *c, uint8_t *mem, int kind, uint64_t pc, uint32_t insn)
{
    (void)mem;
    if (kind == RL_ARM64_FAULT_UNDEFINED) {
        if (insn & 0xffff0000u)
            return -1;
        mac_fault f = { .sig = MAC_SIGILL, .code = 2, .addr = pc, .pc = pc, .esr = 0x02000000u };
        return mac_exc_raise(c, EXC_BAD_INSTRUCTION, 1, insn, &f);
    }
    if (kind == RL_ARM64_FAULT_ALIGN) {
        uint64_t a = align_address(c, insn);
        mac_fault f = { .sig = MAC_SIGBUS, .code = 1, .addr = a, .pc = pc, .esr = align_write(insn) ? 0x92000061u : 0x92000021u,
                        .fault_addr = a };
        return mac_exc_raise(c, EXC_BAD_ACCESS, 0x101, (int64_t)a, &f);
    }
    return -1;
}

#endif

void mac_exc_install(void)
{
    (void)rl_fault_add_hook(mem_hook);
#if !defined(RL_MAC_X64)
    rl_arm64_set_fault_hook(fault_hook);
#endif
}
