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
 * the signal; with the signal blocked or ignored it re-runs the fault for ever). A memory fault in lifted code is a
 * host fault at a host pc, where no guest state can be told: it is not raised (a stop report).
 */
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

/**
 * @brief exception_deliver at one level: the upcall behavior names, sent to port (consumed) for exception type with
 * code[2]. The handler's return code, or KERN_FAILURE when it cannot be sent. Under Rosetta a dead port at a level
 * ends the process (oracle exc1x.out: Rosetta prints its error and aborts).
 */
static int32_t deliver(rl_ctx *c, mac_right port, int32_t behavior, int32_t flavor, int type, const int64_t code[2])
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
            kr = mac_thread_exc_state(c, true, (int32_t)get32(reply, 12), old, &cnt);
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
    int32_t kr = th ? deliver(c, port, behavior, flavor, type, codes) : KERN_FAILURE;
    if (kr != KERN_SUCCESS && mac_task_exc_action(type, &port, &behavior, &flavor))
        kr = deliver(c, port, behavior, flavor, type, codes);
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

void mac_exc_install(void) { rl_arm64_set_fault_hook(fault_hook); }

#endif
