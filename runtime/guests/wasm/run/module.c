#include <relift/finish.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wasm.h>

extern const rl_wasm_module m_module;

#ifdef RL_WASM_WASI
/** No ambient environment or directory access. Only leading host options
 * are consumed; a second -- passes all following arguments literally. */
static int configure(int argc, char **argv)
{
    size_t count = (size_t)argc + 1;
    const char **env = calloc(count, sizeof *env);
    const char **guest = calloc(count, sizeof *guest);
    const char **host = calloc(count, sizeof *host);
    int rc = -1, nenv = 0, npre = 0, i = 1;
    if (!env || !guest || !host)
        goto done;
    while (i < argc) {
        char *arg = argv[i];
        if (!strcmp(arg, "--")) {
            i++;
            break;
        }
        if (!strncmp(arg, "--wasi-dir=", 11)) {
            char *key = arg + 11, *eq = strchr(key, '=');
            if (!eq || eq == key || !eq[1] || *key != '/')
                goto done;
            *eq = '\0';
            guest[npre] = key;
            host[npre++] = eq + 1;
        } else if (!strncmp(arg, "--wasi-env=", 11)) {
            char *key = arg + 11, *eq = strchr(key, '=');
            if (!eq || eq == key)
                goto done;
            env[nenv++] = key;
        } else {
            break;
        }
        i++;
    }
    memmove(argv + 1, argv + i, (size_t)(argc - i + 1) * sizeof *argv);
    rc = rl_wasi_init(argc - i + 1, (const char **)argv, env, npre, guest, host);
done:
    free(env);
    free(guest);
    free(host);
    return rc;
}
#endif

int main(int argc, char **argv)
{
#ifdef RL_WASM_WASI
    if (configure(argc, argv)) {
        fprintf(stderr, "WASI: cannot initialize; expected --wasi-dir=/guest=host or --wasi-env=NAME=value\n");
        return rl_finish_main(1);
    }
#else
    (void)argc;
    (void)argv;
#endif
    int64_t entry = rl_wasm_export_index(&m_module, "_start", RL_WASM_FUNC);
    if (entry < 0 || m_module.func_arity[entry][0] || rl_wasm_word_arity(&m_module, (uint32_t)entry, 1) > 1) {
        fprintf(stderr, "WebAssembly: expected _start with no parameters and at most one scalar result\n");
        return rl_finish_main(1);
    }
    uint8_t *mem;
    rl_ctx *c = rl_wasm_new(&m_module, &mem);
    if (!c) {
        fprintf(stderr, "WebAssembly: cannot allocate instance\n");
        return rl_finish_main(1);
    }
    uint64_t result = 0;
    int trap = rl_wasm_instantiate(c, mem);
    if (!trap)
        trap = rl_wasm_call(c, mem, (uint32_t)entry, NULL, &result);
    if (trap == RL_WASM_TRAP_EXIT) {
        result = c->exit_code;
        trap = 0;
    }
    if (trap)
        fprintf(stderr, "WebAssembly: %s\n", rl_wasm_trap_message((uint32_t)trap));
#ifdef RL_WASM_GPU
    extern void rl_wasm_gpu_close(void);
    rl_wasm_gpu_close();
#endif
    rl_wasm_free(c, mem);
    return rl_finish_main(trap ? 1 : (int)result);
}