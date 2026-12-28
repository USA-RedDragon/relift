/** @file sys_seccomp.c
 * @brief Immutable guest syscall policy. Each node has only forward edges;
 * every path terminates in a decision and every scratch read has a writer.
 */
#include "arch.h"
#include "compat.h"
#include "gorder.h"
#include "linux_priv.h"

#include <stdlib.h>
#include <string.h>

typedef struct rule {
    uint16_t op;
    uint8_t yes, no;
    uint32_t k;
} rule;

typedef struct lx_filter {
    struct lx_filter *older;
    unsigned refs, cost, count;
    rule nodes[];
} lx_filter;

enum {
    TSYNC = 1,
    KILL_THREAD = 0, TRAP = 0x30000, ERRNO_RESULT = 0x50000, NOTIFY = 0x7fc00000,
    TRACE = 0x7ff00000, LOG = 0x7ffc0000, ALLOW = 0x7fff0000, MAX_RULES = 4096, MAX_COST = 32768
};
#define KILL_PROCESS UINT32_C(0x80000000)

lx_mutex lx_exec_policy = LX_MUTEX_INIT;

void lx_filter_ref(lx_px *px)
{
    if (px->filter)
        __atomic_add_fetch(&px->filter->refs, 1, __ATOMIC_RELAXED);
}

static void filter_unref(lx_filter *f)
{
    while (f && !__atomic_sub_fetch(&f->refs, 1, __ATOMIC_ACQ_REL)) {
        lx_filter *older = f->older;
        free(f);
        f = older;
    }
}

void lx_filter_drop(lx_px *px)
{
    lx_filter *f = px->filter;
    px->filter = NULL;
    __atomic_store_n(&px->seccomp, 0, __ATOMIC_RELEASE);
    filter_unref(f);
}

static bool verify(const lx_filter *f)
{
    uint16_t init[MAX_RULES];
    memset(init, 0xff, sizeof init);
    init[0] = 0;
    for (unsigned i = 0; i < f->count; i++) {
        rule r = f->nodes[i];
        uint16_t defined = init[i];
        unsigned left = f->count - i - 1;
        switch (r.op) {
        case 0x06: case 0x16: continue;
        case 0x20:
            if (r.k >= 64 || (r.k & 3))
                return false;
            break;
        case 0x02: case 0x03:
            if (r.k >= 16)
                return false;
            defined |= (uint16_t)(1u << r.k);
            break;
        case 0x60: case 0x61:
            if (r.k >= 16 || !(defined & (1u << r.k)))
                return false;
            break;
        case 0x05:
            if (r.k >= left)
                return false;
            init[i + 1 + r.k] &= defined;
            continue;
        case 0x15: case 0x1d: case 0x25: case 0x2d:
        case 0x35: case 0x3d: case 0x45: case 0x4d:
            if (r.yes >= left || r.no >= left)
                return false;
            init[i + 1 + r.yes] &= defined;
            init[i + 1 + r.no] &= defined;
            continue;
        case 0x34:
            if (!r.k)
                return false;
            break;
        case 0x64: case 0x74:
            if (r.k >= 32)
                return false;
            break;
        case 0x00: case 0x01: case 0x80: case 0x81: case 0x07: case 0x87:
        case 0x04: case 0x0c: case 0x14: case 0x1c: case 0x24: case 0x2c:
        case 0x3c: case 0x44: case 0x4c: case 0x54: case 0x5c: case 0x6c:
        case 0x7c: case 0x84: case 0xa4: case 0xac: break;
        default: return false;
        }
        if (!left)
            return false;
        init[i + 1] &= defined;
    }
    return true;
}

static uint32_t decision(const lx_filter *f, const uint32_t data[16])
{
    uint32_t a = 0, x = 0, scratch[16] = {0};
    for (unsigned i = 0; i < f->count;) {
        rule r = f->nodes[i++];
        uint32_t v = r.op & 8 ? x : r.k;
        switch (r.op) {
        case 0x06: return r.k;
        case 0x16: return a;
        case 0x20: a = data[r.k / 4]; break;
        case 0x00: a = r.k; break;
        case 0x01: x = r.k; break;
        case 0x80: a = 64; break;
        case 0x81: x = 64; break;
        case 0x02: scratch[r.k] = a; break;
        case 0x03: scratch[r.k] = x; break;
        case 0x60: a = scratch[r.k]; break;
        case 0x61: x = scratch[r.k]; break;
        case 0x07: x = a; break;
        case 0x87: a = x; break;
        case 0x05: i += r.k; break;
        case 0x15: case 0x1d: i += a == v ? r.yes : r.no; break;
        case 0x25: case 0x2d: i += a > v ? r.yes : r.no; break;
        case 0x35: case 0x3d: i += a >= v ? r.yes : r.no; break;
        case 0x45: case 0x4d: i += (a & v) ? r.yes : r.no; break;
        case 0x04: case 0x0c: a += v; break;
        case 0x14: case 0x1c: a -= v; break;
        case 0x24: case 0x2c: a *= v; break;
        case 0x34: case 0x3c:
            if (!v)
                return KILL_THREAD;
            a /= v;
            break;
        case 0x44: case 0x4c: a |= v; break;
        case 0x54: case 0x5c: a &= v; break;
        case 0x64: case 0x6c: a <<= v & 31; break;
        case 0x74: case 0x7c: a >>= v & 31; break;
        case 0x84: a = 0u - a; break;
        case 0xa4: case 0xac: a ^= v; break;
        default: return KILL_PROCESS;
        }
    }
    return KILL_PROCESS;
}

static bool known_action(uint32_t action)
{
    switch (action) {
    case KILL_PROCESS: case KILL_THREAD: case TRAP: case ERRNO_RESULT:
    case NOTIFY: case TRACE: case LOG: case ALLOW: return true;
    default: return false;
    }
}

static bool filter_ancestor(const lx_filter *ancestor, const lx_filter *latest)
{
    if (!ancestor)
        return true;
    for (; latest; latest = latest->older)
        if (latest == ancestor)
            return true;
    return false;
}

static int64_t install(lx_px *px, lx_filter *f, bool sync)
{
    if (px->seccomp == 1)
        return -L_EINVAL;
    f->older = px->filter;
    f->cost = f->count + (f->older ? f->older->cost + 4 : 0);
    if (f->cost > MAX_COST)
        return -L_ENOMEM;
    if (sync)
        for (lx_thread *t = lx.threads; t; t = t->next)
            if (t != lx_cur() && (t->px.seccomp == 1 || !filter_ancestor(t->px.filter, f->older)))
                return t->tid;
    px->filter = f;
    __atomic_store_n(&px->seccomp, 2, __ATOMIC_RELEASE);
    if (sync) {
        bool nnp = lx_no_new_privs();
        for (lx_thread *t = lx.threads; t; t = t->next) {
            if (t == lx_cur())
                continue;
            lx_filter *previous = t->px.filter;
            t->px.filter = f;
            lx_filter_ref(&t->px);
            filter_unref(previous);
            if (nnp)
                __atomic_store_n(&t->px.no_new_privs, true, __ATOMIC_RELEASE);
            __atomic_store_n(&t->px.seccomp, 2, __ATOMIC_RELEASE);
        }
    }
    return 0;
}

static uint32_t audit_arch(void)
{
    if (!strcmp(lx_arch_name, "x86_64"))
        return 0xc000003e;
    if (!strcmp(lx_arch_name, "i386"))
        return 0x40000003;
    if (!strcmp(lx_arch_name, "arm"))
        return 0x40000028;
    if (!strcmp(lx_arch_name, "aarch64"))
        return 0xc00000b7;
    if (!strcmp(lx_arch_name, "riscv32"))
        return 0x400000f3;
    if (!strcmp(lx_arch_name, "riscv64"))
        return 0xc00000f3;
    return 0;
}

int64_t lx_seccomp(uint32_t op, uint32_t flags, uint64_t arg)
{
    if ((flags && (op != 1 || flags != TSYNC)) || !audit_arch())
        return -L_EINVAL;
    lx_px *px = &lx_cur()->px;
    if (op == 2) {
        uint32_t action;
        if (!lx_get_u32(arg, &action))
            return -L_EFAULT;
        return known_action(action) ? 0 : -L_ENOTSUP;
    }
    if (op == 3) {
        const uint16_t sizes[] = {lx_g16(80), lx_g16(24), lx_g16(64)};
        return lx_put(arg, sizes, sizeof sizes) ? 0 : -L_EFAULT;
    }
    if (op == 0) {
        lx_mutex_lock(&lx_big);
        bool valid = !arg && px->seccomp != 2;
        if (valid)
            __atomic_store_n(&px->seccomp, 1, __ATOMIC_RELEASE);
        lx_mutex_unlock(&lx_big);
        return valid ? 0 : -L_EINVAL;
    }
    if (op != 1 || __atomic_load_n(&px->seccomp, __ATOMIC_ACQUIRE) == 1)
        return -L_EINVAL;
    uint16_t n;
    uint64_t address;
    if (!lx_get_u16(arg, &n) || !lx_get_ptr(arg + lx_arch_word, &address))
        return -L_EFAULT;
    if (!n || n > MAX_RULES)
        return -L_EINVAL;
    if (!lx_no_new_privs() && !lx_cred_capable(21))
        return -L_EACCES;
    lx_filter *f = malloc(sizeof *f + n * sizeof(rule));
    if (!f)
        return -L_ENOMEM;
    f->refs = 1;
    f->count = n;
    if (!lx_get(f->nodes, address, n * sizeof(rule))) {
        free(f);
        return -L_EFAULT;
    }
    for (unsigned i = 0; i < n; i++) {
        f->nodes[i].op = lx_g16(f->nodes[i].op);
        f->nodes[i].k = lx_g32(f->nodes[i].k);
    }
    if (!verify(f)) {
        free(f);
        return -L_EINVAL;
    }
    lx_mutex_lock(&lx_exec_policy);
    lx_mutex_lock(&lx_big);
    int64_t result = install(px, f, flags == TSYNC);
    lx_mutex_unlock(&lx_big);
    lx_mutex_unlock(&lx_exec_policy);
    if (result)
        free(f);
    return result;
}

static const char digits[] = "0123456789abcdef";

/** @brief Measures when out is NULL. Store oldest first so reload can prepend each verified layer. */
size_t lx_filter_save(const lx_px *px, char *out)
{
    size_t len = 1;
    for (const lx_filter *f = px->filter; f; f = f->older)
        len += 6 + 2 * sizeof(rule) * f->count;
    if (!out)
        return len;
    *out = digits[px->seccomp];
    out[len] = 0;
    char *p = out + len;
    for (const lx_filter *f = px->filter; f; f = f->older) {
        const uint8_t *raw = (const uint8_t *)f->nodes;
        for (size_t n = sizeof(rule) * f->count; n; n--) {
            *--p = digits[raw[n - 1] & 15];
            *--p = digits[raw[n - 1] >> 4];
        }
        *--p = ':';
        for (unsigned shift = 0; shift < 16; shift += 4)
            *--p = digits[(f->count >> shift) & 15];
        *--p = ':';
    }
    return len;
}

static bool decode(const char *s, unsigned n, unsigned *value)
{
    *value = 0;
    for (unsigned i = 0; i < n; i++) {
        const char *d = strchr(digits, s[i]);
        if (!s[i] || !d)
            return false;
        *value = (*value << 4) | (unsigned)(d - digits);
    }
    return true;
}

bool lx_filter_restore(lx_px *px, const char *state)
{
    if (!state)
        return true;
    size_t left = strcspn(state, ";");
    if (left == 1 && (*state == '0' || *state == '1')) {
        px->seccomp = (uint8_t)(*state - '0');
        return true;
    }
    if (left < 2 || *state++ != '2')
        return false;
    unsigned cost = 0;
    for (left--; left;) {
        unsigned n;
        if (left < 6 || state[0] != ':' || state[5] != ':' || !decode(state + 1, 4, &n) || !n || n > MAX_RULES)
            goto bad;
        cost += n + (cost ? 4 : 0);
        size_t bytes = n * sizeof(rule);
        if (cost > MAX_COST || left < 6 + 2 * bytes)
            goto bad;
        lx_filter *f = malloc(sizeof *f + bytes);
        if (!f)
            goto bad;
        f->refs = 1;
        f->older = px->filter;
        f->cost = cost;
        f->count = n;
        px->filter = f;
        state += 6;
        for (size_t i = 0; i < bytes; i++, state += 2) {
            unsigned v;
            if (!decode(state, 2, &v))
                goto bad;
            ((uint8_t *)f->nodes)[i] = (uint8_t)v;
        }
        if (!verify(f))
            goto bad;
        left -= 6 + 2 * bytes;
    }
    px->seccomp = 2;
    return true;
bad:
    lx_filter_drop(px);
    return false;
}

static bool strict_allows(uint32_t arch, uint32_t nr)
{
    if (arch == 0xc000003e)
        return nr == 0 || nr == 1 || nr == 60 || nr == 15;
    if (arch == 0xc00000b7 || arch == 0x400000f3 || arch == 0xc00000f3)
        return nr == 63 || nr == 64 || nr == 93 || nr == 139;
    return nr == 3 || nr == 4 || nr == 1 || nr == 119;
}

int lx_seccomp_check(rl_ctx *c, uint8_t *mem, uint32_t nr, const uint64_t args[6])
{
    lx_thread *t = lx_cur();
    uint32_t arch = audit_arch();
    int sig = L_SIGSYS;
    bool process = true;
    lx_mutex_lock(&lx_big);
    uint8_t mode = t->px.seccomp;
    if (mode == 1) {
        lx_mutex_unlock(&lx_big);
        if (strict_allows(arch, nr))
            return -1;
        sig = L_SIGKILL;
    } else {
        uint64_t pc = lx_arch_pc(c) + lx_arch_trap_bias();
        uint32_t data[16] = {nr, arch, (uint32_t)pc, (uint32_t)(pc >> 32)};
        for (unsigned i = 0; i < 6; i++) {
            data[4 + 2 * i] = (uint32_t)args[i];
            data[5 + 2 * i] = (uint32_t)(args[i] >> 32);
        }
        uint32_t result = ALLOW;
        for (const lx_filter *f = t->px.filter; f; f = f->older) {
            uint32_t v = decision(f, data);
            if ((int32_t)(v & 0xffff0000u) < (int32_t)(result & 0xffff0000u))
                result = v;
        }
        lx_mutex_unlock(&lx_big);
        uint32_t value = result & 0xffff;
        switch (result & 0xffff0000u) {
        case ALLOW: case LOG: return -1;
        case ERRNO_RESULT:
            lx_arch_sys_result(c, -(int64_t)(value > 4095 ? 4095 : value));
            return lx_signal_deliver(c, mem);
        case TRACE: case NOTIFY:
            lx_arch_sys_result(c, -L_ENOSYS);
            return lx_signal_deliver(c, mem);
        case TRAP: {
            lx_mutex_lock(&lx_big);
            bool ignored = lx.sig[L_SIGSYS].handler == L_SIG_IGN;
            lx_mutex_unlock(&lx_big);
            if (!(t->blocked & (UINT64_C(1) << (L_SIGSYS - 1))) && !ignored) {
                uint8_t info[L_SIGINFO_BYTES] = {0};
                uint32_t header[] = {L_SIGSYS, value, 1};
                unsigned u = lx_siginfo_union_offset();
                memcpy(info, header, sizeof header);
                memcpy(info + u, &pc, lx_arch_word);
                memcpy(info + u + lx_arch_word, &nr, 4);
                memcpy(info + u + lx_arch_word + 4, &arch, 4);
                lx_signal_post_info(t, L_SIGSYS, info);
                return lx_signal_deliver(c, mem);
            }
            break;
        }
        case KILL_THREAD: process = false; break;
        default: break;
        }
    }
    lx_mutex_lock(&lx_big);
    process = process || lx.live <= 1;
    if (process)
        lx.death_signal = sig;
    lx_mutex_unlock(&lx_big);
    if (process) {
        rl_pend_exit_process(c, 128u + (uint32_t)sig);
    } else {
        rl_pend_exit_thread(c);
    }
    return RL_PENDING;
}
