/** @file command.c
 * WASI preview 1 command host. Guest offsets are relative to the lifted
 * module's reservation, not the enclosing command's linear memory.
 */
#include <relift/finish.h>
#include <wasm.h>
#include <stdio.h>
#include <stdlib.h>
#include <wasi/api.h>

extern const rl_wasm_module command_module;
static uint32_t nargs, arg_bytes;
static char **args;

#define W(name) RL_LIFTED(rlw_wasi_snapshot_preview1__##name)
#define ARG(i) ((uint32_t)c->fp[i])
#define RET(err) do { c->fp[0] = (err); return RL_OK; } while (0)
#define CHECK(at, len) do { if ((uint64_t)(at) + (len) > c->mem_size) RET(__WASI_ERRNO_FAULT); } while (0)

W(args_sizes_get)
{
    CHECK(ARG(0), 4);
    CHECK(ARG(1), 4);
    rl_st32(mem, ARG(0), nargs);
    rl_st32(mem, ARG(1), arg_bytes);
    RET(0);
}

W(args_get)
{
    uint32_t at = ARG(0), buf = ARG(1);
    CHECK(at, 4ull * nargs);
    CHECK(buf, arg_bytes);
    for (uint32_t i = 0; i < nargs; i++) {
        size_t len = strlen(args[i]) + 1;
        rl_st32(mem, at + 4 * i, buf);
        memcpy(mem + buf, args[i], len);
        buf += len;
    }
    RET(0);
}

W(fd_write)
{
    uint32_t at = ARG(1), n = ARG(2), out = ARG(3);
    CHECK(at, 8ull * n);
    CHECK(out, 4);
    __wasi_ciovec_t *vec = calloc(n ? n : 1, sizeof *vec);
    if (!vec)
        RET(__WASI_ERRNO_NOMEM);
    for (uint32_t i = 0; i < n; i++, at += 8) {
        uint32_t p = rl_ld32(mem, at), len = rl_ld32(mem, at + 4);
        if ((uint64_t)p + len > c->mem_size) {
            free(vec);
            RET(__WASI_ERRNO_FAULT);
        }
        vec[i].buf = mem + p;
        vec[i].buf_len = len;
    }
    __wasi_size_t written;
    __wasi_errno_t err = __wasi_fd_write(ARG(0), vec, n, &written);
    free(vec);
    if (!err)
        rl_st32(mem, out, written);
    RET(err);
}

W(fd_fdstat_get)
{
    __wasi_fdstat_t stat = {0};
    CHECK(ARG(1), sizeof stat);
    __wasi_errno_t err = __wasi_fd_fdstat_get(ARG(0), &stat);
    if (!err)
        memcpy(mem + ARG(1), &stat, sizeof stat);
    RET(err);
}

W(fd_seek)
{
    __wasi_filesize_t pos;
    CHECK(ARG(3), sizeof pos);
    __wasi_errno_t err = __wasi_fd_seek(ARG(0), (int64_t)c->fp[1], ARG(2), &pos);
    if (!err)
        rl_st64(mem, ARG(3), pos);
    RET(err);
}

W(fd_close)
{
    (void)mem;
    RET(__wasi_fd_close(ARG(0)));
}

W(proc_exit)
{
    c->exit_code = ARG(0);
    return rl_wasm_trap(c, mem, RL_WASM_TRAP_EXIT, c->pc);
}

int main(int argc, char **argv)
{
    const rl_wasm_module *m = &command_module;
    int64_t entry = rl_wasm_export_index(m, "_start", RL_WASM_FUNC);
    if (entry < 0 || m->func_arity[entry][0] || m->func_arity[entry][1] || m->mem_shared) {
        fprintf(stderr, "expected a single-threaded command with _start: () -> ()\n");
        return rl_finish_main(1);
    }
    args = argv;
    nargs = (uint32_t)argc;
    for (int i = 0; i < argc; i++)
        arg_bytes += strlen(argv[i]) + 1;

    /** Bound the stable reservation to 64 MiB on this 32-bit host. */
    uint8_t *mem;
    uint64_t limit = m->mem_max < 1024 ? m->mem_max : 1024;
    rl_ctx *c = m->has_memory ? rl_wasm_new_import(m, m->mem_min, limit, &mem) : rl_wasm_new(m, &mem);
    if (!c) {
        fprintf(stderr, "cannot allocate command memory (64 MiB guest limit)\n");
        return rl_finish_main(1);
    }
    int trap = rl_wasm_instantiate(c, mem);
    if (!trap)
        trap = rl_wasm_call(c, mem, (uint32_t)entry, NULL, NULL);
    if (trap && trap != RL_WASM_TRAP_EXIT)
        fprintf(stderr, "trap: %s at %#llx\n", rl_wasm_trap_message(trap), (unsigned long long)c->trap_pc);
    int status = trap == RL_WASM_TRAP_EXIT ? (int)c->exit_code : !!trap;
    rl_wasm_free(c, mem);
    return rl_finish_main(status);
}
