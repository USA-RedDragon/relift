#include <stdio.h>
#include <wasm.h>

extern const rl_wasm_module m_module;

int main(void)
{
    int64_t entry = rl_wasm_export_index(&m_module, "_start", RL_WASM_FUNC);
    if (entry < 0 || m_module.func_arity[entry][0] || m_module.func_arity[entry][1] > 1) {
        fprintf(stderr, "WebAssembly: expected _start with no parameters and at most one result\n");
        return 1;
    }
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&m_module, &mem);
    if (!c) {
        fprintf(stderr, "WebAssembly: cannot allocate instance\n");
        return 1;
    }
    uint64_t result = 0;
    int trap = rl_wasm_instantiate(c, mem);
    if (!trap)
        trap = rl_wasm_call(c, mem, (uint32_t)entry, NULL, &result);
    if (trap)
        fprintf(stderr, "WebAssembly: %s\n", rl_wasm_trap_message((uint32_t)trap));
    rl_wasm_free(c, mem);
    return trap ? 1 : (int)result;
}
