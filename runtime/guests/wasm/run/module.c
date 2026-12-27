#include <relift/finish.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wasm.h>

extern const rl_wasm_module m_module;

#ifdef RL_WASM_WASI
static int parse_socket(char *value, int connect, rl_wasi_socket *socket)
{
    char *colon = strchr(value, ':');
    char *digits = colon ? colon + 1 : value;
    int port = 0;
    for (const char *p = digits; *p; p++) {
        if (*p < '0' || *p > '9')
            return -1;
        port = port * 10 + (*p - '0');
        if (port > 65535)
            return -1;
    }
    if (port == 0 || colon == value)
        return -1;
    if (colon)
        *colon = '\0';
    *socket = (rl_wasi_socket){.address = colon ? value : "127.0.0.1", .port = port, .connect = connect};
    return 0;
}

/** No ambient environment, directory or network access. Only leading host options
 * are consumed; a second -- passes all following arguments literally. */
static int configure(int argc, char **argv)
{
    size_t count = (size_t)argc + 1;
    const char **env = calloc(count, sizeof *env);
    const char **guest = calloc(count, sizeof *guest);
    const char **host = calloc(count, sizeof *host);
    rl_wasi_socket *sockets = calloc(count, sizeof *sockets);
    int rc = -1, nenv = 0, npre = 0, nsock = 0, i = 1;
    if (!env || !guest || !host || !sockets)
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
        } else if (!strncmp(arg, "--wasi-listen=", 14)) {
            if (parse_socket(arg + 14, 0, &sockets[nsock]))
                goto done;
            nsock++;
        } else if (!strncmp(arg, "--wasi-connect=", 15)) {
            if (parse_socket(arg + 15, 1, &sockets[nsock]))
                goto done;
            nsock++;
        } else {
            break;
        }
        i++;
    }
    memmove(argv + 1, argv + i, (size_t)(argc - i + 1) * sizeof *argv);
    rc = rl_wasi_init_sockets(argc - i + 1, (const char **)argv, env, npre, guest, host, nsock, sockets);
done:
    free(sockets);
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
        fprintf(stderr, "WASI: cannot initialize; expected --wasi-dir=/guest=host, --wasi-env=NAME=value, "
                        "--wasi-listen=[IP:]PORT or --wasi-connect=[IP:]PORT\n");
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