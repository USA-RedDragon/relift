/* Link only the static cartridge source set, including the normal dispatcher. */
#include "core.h"
#include <assert.h>

static uint64_t hit(rl_ctx *c, uint8_t *mem) { return rl_common(c)->thread == rl_thread_current() && !mem; }

int main(void)
{
    const rl_guest_desc guest = {.page_size = 1024, .address_bits = 16, .tick_hz = 4194304};
    const rl_cpu_desc cpu = {.ctx_size = 64, .ctx_align = 32, .common_offset = 8};
    const rl_fn_entry a = {.guest_addr = 42, .fn = hit}, b = {.guest_addr = 48, .guest_size = 4, .flags = RL_FN_RANGE, .fn = hit};
    const rl_unit x = {.abi_version = RL_ABI_VERSION, .ctx_size = 64, .fn_count = 1, .fns = &a};
    rl_unit y = x;
    y.fns = &b;
    const rl_unit *units[] = {&x, &y};
    assert(!rl_core_init(&guest, &cpu));
    assert(!rl_units_register(units, 2));
    assert(rl_dispatch_find(42) == hit && !rl_dispatch_find(43));
    assert(rl_dispatch_find(51) == hit && !rl_dispatch_find(52));
    assert(rl_dispatch_reserve(0, UINT64_MAX) != 0);
    struct rl_thread *t = rl_thread_alloc();
    assert(t && (uintptr_t)t->ctx % 32 == 0);
    rl_thread_bind(t);
    assert(rl_common(t->ctx)->pend.sp == RL_SP_NONE && rl_common(t->ctx)->disp_count == 10);
    assert(rl_dispatch_find(42)(t->ctx, NULL));
    assert(rl_pend_exit_process(t->ctx, 91) == RL_PENDING && rl_common(t->ctx)->pend.code == 91);
    rl_thread_bind(NULL);
    rl_thread_free(t);
    rl_units_reset();
    assert(!rl_dispatch_find(42));
}
