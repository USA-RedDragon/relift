#include "wasm.h"
#include "uvwasi.h"
#include "wasi_serdes.h"
#include <assert.h>
#include <string.h>
#include <unistd.h>

RL_LIFTED(rlw_wasi_snapshot_preview1__args_sizes_get);
RL_LIFTED(rlw_wasi_snapshot_preview1__environ_sizes_get);
RL_LIFTED(rlw_wasi_snapshot_preview1__fd_read);
RL_LIFTED(rlw_wasi_snapshot_preview1__path_open);
RL_LIFTED(rlw_wasi_snapshot_preview1__poll_oneoff);

static void check_sizes(rl_fn call, uint32_t size)
{
    uint8_t mem[16], before[sizeof mem];
    memset(mem, 0xab, sizeof mem);
    memcpy(before, mem, sizeof mem);
    uint64_t args[] = {8, sizeof mem - 3};
    rl_ctx c = {.mem_size = sizeof mem, .fp = args};
    assert(call(&c, mem) == RL_OK && args[0] == UVWASI_EFAULT);
    assert(memcmp(mem, before, sizeof mem) == 0);

    args[0] = 8;
    args[1] = sizeof mem - 4;
    assert(call(&c, mem) == RL_OK && args[0] == UVWASI_ESUCCESS);
    assert(uvwasi_serdes_read_uint32_t(mem, 8) == 1);
    assert(uvwasi_serdes_read_uint32_t(mem, sizeof mem - 4) == size);
}

static void check_poll(void)
{
    uint8_t mem[96] = {0}, before[sizeof mem];
    uvwasi_serdes_write_uint64_t(mem, 0, 42);
    memcpy(before, mem, sizeof mem);
    uint64_t args[] = {0, 48, 1, sizeof mem - 3};
    rl_ctx c = {.mem_size = sizeof mem, .fp = args};
    assert(rlw_wasi_snapshot_preview1__poll_oneoff(&c, mem) == RL_OK && args[0] == UVWASI_EFAULT);
    assert(memcmp(mem, before, sizeof mem) == 0);

    args[0] = 0;
    args[3] = sizeof mem - 4;
    assert(rlw_wasi_snapshot_preview1__poll_oneoff(&c, mem) == RL_OK && args[0] == UVWASI_ESUCCESS);
    assert(uvwasi_serdes_read_uint64_t(mem, 48) == 42);
    assert(uvwasi_serdes_read_uint32_t(mem, sizeof mem - 4) == 1);
}

int main(void)
{
    const char *argv[] = {"test"}, *env[] = {"KEY=VALUE", NULL}, *dir[] = {"."};
    assert(rl_wasi_init(1, argv, env, 1, dir, dir) == 0);
    check_sizes(rlw_wasi_snapshot_preview1__args_sizes_get, sizeof "test");
    check_sizes(rlw_wasi_snapshot_preview1__environ_sizes_get, sizeof "KEY=VALUE");
    check_poll();
    uint8_t mem[64] = "sample";
    uint64_t args[] = {3, 0, 0, 6, UVWASI_O_CREAT, UVWASI_RIGHT_FD_READ, 0, 0, 61};
    rl_ctx c = {.mem_size = sizeof mem, .fp = args};
    assert(rlw_wasi_snapshot_preview1__path_open(&c, mem) == RL_OK && args[0] == UVWASI_EFAULT);
    assert(access("sample", F_OK) != 0);
    args[0] = 16;
    args[1] = 61;
    assert(rlw_wasi_snapshot_preview1__args_sizes_get(&c, mem) == RL_OK && args[0] == UVWASI_EFAULT);
    assert(mem[16] == 0);
    uvwasi_serdes_write_uint32_t(mem, 16, 32);
    uvwasi_serdes_write_uint32_t(mem, 20, 1);
    args[0] = 0;
    args[1] = 16;
    args[2] = 1;
    args[3] = 61;
    assert(rlw_wasi_snapshot_preview1__fd_read(&c, mem) == RL_OK && args[0] == UVWASI_EFAULT);
    assert(mem[32] == 0);
    args[0] = 0;
    args[3] = 60;
    assert(rlw_wasi_snapshot_preview1__fd_read(&c, mem) == RL_OK && args[0] == UVWASI_ESUCCESS);
    assert(mem[32] == 'x' && uvwasi_serdes_read_uint32_t(mem, 60) == 1);
}
