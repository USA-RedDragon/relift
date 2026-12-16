#include "wasm.h"
#include <assert.h>

static uint8_t storage[131072];
static uint32_t grow(rl_ctx *c, uint32_t n)
{
    assert(n == 1);
    rl_wasm_publish_size(c, sizeof storage);
    return 1;
}
static uint32_t wait_on(uint64_t a, uint64_t expected, uint64_t timeout, uint64_t width)
{
    assert(a == 0 && expected == 7 && !timeout && width == 4);
    return 2;
}
static uint32_t notify(uint64_t a, uint32_t n) { return a == 4 && n == 3; }

int main(void)
{
    const rl_wasm_module m = {.has_memory = 1, .mem_shared = 1, .mem_min = 1, .mem_max = 2};
    const rl_wasm_memory_ops ops = {grow, wait_on, notify};
    assert(!rl_wasm_external_memory(storage, 3, sizeof storage, &ops));
    struct rl_wasm_shared *s = rl_wasm_external_memory(storage, 65536, sizeof storage, &ops);
    assert(s);
    uint8_t *a, *b;
    rl_ctx *one = rl_wasm_new_on_memory(&m, s, &a);
    rl_ctx *two = rl_wasm_new_on_memory(&m, s, &b);
    rl_wasm_shared_release(s);
    assert(one && two && a == storage && b == storage);
    assert(rl_wasm_grow(one, a, 65536, 1) == 1);
    rl_wasm_publish_size(two, 65536);
    assert(rl_wasm_size(two) == sizeof storage);
    rl_wasm_free(one, a);
    assert(rl_wasm_wait(two, b, 0, 7, 0, 4) == 2);
    assert(rl_wasm_notify(two, b, 4, 3) == 1);
    rl_wasm_free(two, b);
    storage[0] = 1;
    return 0;
}
