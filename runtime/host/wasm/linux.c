/** @file linux.c
 * Static x86-64 Linux commands on WASI preview 1. The image is linked in;
 * only the output descriptors cross the host boundary.
 */
#include <relift/finish.h>
#include <relift/x64/abi.h>
#include <stdio.h>
#include <wasi/api.h>

extern const rl_unit rl_unit_linux_0;
static const uint8_t image[] = {
#embed "image.bin"
};
static uint8_t memory[RL_IMAGE_BASE + sizeof image + (1u << 20)];

/** Without page protection, compare the lifted span at every guarded entry. */
uint32_t rl_code_rewritten = 1;
int rl_code_pristine(uint64_t lo, uint64_t hi)
{
    return lo >= RL_IMAGE_BASE && hi >= lo && hi <= RL_IMAGE_BASE + sizeof image &&
           !memcmp(memory + lo, image + (lo - RL_IMAGE_BASE), hi - lo);
}

int rl_code_rewrite(uint64_t lo, uint64_t hi)
{
    fprintf(stderr, "modified Linux code at %#llx..%#llx is not supported\n", (unsigned long long)lo,
            (unsigned long long)hi);
    return 1;
}

/** One thread runs, so a spent budget has no other thread to give way to: it is renewed. */
void rl_preempt(rl_ctx *c) { __atomic_store_n(&c->time.budget, INT64_MAX, __ATOMIC_RELAXED); }

uint64_t rl_rtcode_enter(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    return RL_PENDING;
}

uint64_t rl_dispatch_jump_miss(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    fprintf(stderr, "no Linux code at %#llx\n", (unsigned long long)c->pc);
    return RL_PENDING;
}

/* Lifted calls check the return address even for ordinary CALL/RET pairs.
 * Propagate the x64 pending record; this command has no redirect loop, so
 * an unexpected return unwinds to main's failure path. */
uint64_t rl_x64_ret_elsewhere(rl_ctx *c, uint64_t to, uint64_t pc)
{
    if (to != RL_PENDING || c->pend.kind == RL_PEND_NONE) {
        c->pc = pc;
        c->pend = (rl_pending){.pc = to, .sp = RL_SP_NONE, .kind = RL_PEND_REDIRECT};
    }
    return RL_PENDING;
}

static int64_t linux_write(uint8_t *mem, uint64_t fd, uint64_t at, uint64_t len)
{
    if (fd != 1 && fd != 2)
        return -9;
    if (at > sizeof memory || len > sizeof memory - at)
        return -14;
    __wasi_ciovec_t vec = {.buf = mem + at, .buf_len = (size_t)len};
    __wasi_size_t written;
    __wasi_errno_t err = __wasi_fd_write((int)fd, &vec, 1, &written);
    if (err)
        return err == __WASI_ERRNO_BADF ? -9 : -5;
    return written;
}

int rl_x64_trap(rl_ctx *c, uint8_t *mem, uint32_t code)
{
    if (code != RL_X64_TRAP_SYSCALL) {
        fprintf(stderr, "Linux trap %#x at %#llx\n", code, (unsigned long long)c->pc);
        return RL_PENDING;
    }
    c->r[1] = c->pc;
    c->r[11] = rl_x64_rflags(c) & ~(UINT64_C(1) << 16);
    switch (c->r[0]) {
    case 1:
        c->r[0] = (uint64_t)linux_write(mem, c->r[7], c->r[6], c->r[2]);
        return RL_OK;
    case 60:
    case 231:
        rl_finish_exit((uint32_t)c->r[7] & 255u);
    default:
        c->r[0] = (uint64_t)-38;
        return RL_OK;
    }
}

int rl_x64_guard_trap(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc)
{
    c->pc = pc;
    return rl_x64_trap(c, mem, code);
}

int main(void)
{
    const rl_unit *unit = &rl_unit_linux_0;
    memcpy(memory + RL_IMAGE_BASE, image, sizeof image);
    rl_ctx c = {.pc = RL_IMAGE_ENTRY, .if_ = 1, .mxcsr = RL_X64_MXCSR_DEFAULT, .time = {.budget = INT64_MAX}};
    c.r[4] = (sizeof memory - 64) & ~(size_t)15;
    for (uint32_t i = 0; i < unit->fn_count; i++) {
        if (unit->fns[i].guest_addr == c.pc) {
            unit->fns[i].fn(&c, memory);
            return rl_finish_main(1);
        }
    }
    fprintf(stderr, "missing lifted Linux entry\n");
    return rl_finish_main(1);
}
