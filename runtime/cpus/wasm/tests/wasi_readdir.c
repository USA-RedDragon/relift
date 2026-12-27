#include "wasm.h"
#include "uvwasi.h"
#include "wasi_serdes.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

RL_LIFTED(rlw_wasi_snapshot_preview1__fd_readdir);

static uint32_t read_entries(uint8_t mem[68], uint32_t len, uint64_t cookie)
{
    memset(mem, 0xa5, 68);
    uint64_t args[] = {3, 0, len, cookie, 64};
    rl_ctx c = {.mem_size = 68, .fp = args};
    assert(rlw_wasi_snapshot_preview1__fd_readdir(&c, mem) == RL_OK);
    if (args[0] != UVWASI_ESUCCESS)
        fprintf(stderr, "fd_readdir errno %llu\n", (unsigned long long)args[0]);
    assert(args[0] == UVWASI_ESUCCESS);
    uint32_t used = uvwasi_serdes_read_uint32_t(mem, 64);
    assert(used <= len);
    for (uint32_t pos = used; pos < 64; pos++)
        assert(mem[pos] == 0xa5);
    return used;
}

static void check_entry(const uint8_t *mem)
{
    assert(uvwasi_serdes_read_uint32_t(mem, 16) == 5);
    assert(mem[20] == UVWASI_FILETYPE_REGULAR_FILE);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    const char *args[] = {"test"}, *env[] = {NULL}, *guest[] = {"/fixture"}, *host[] = {argv[1]};
    assert(rl_wasi_init(1, args, env, 1, guest, host) == 0);

    uint8_t first[68], resumed[68], short_read[68];
    assert(read_entries(first, 29, 0) == 29);
    check_entry(first);
    uint64_t cookie = uvwasi_serdes_read_uint64_t(first, 0);
    assert(cookie != 0);
    assert(read_entries(short_read, 8, 0) == 8);
    assert(uvwasi_serdes_read_uint64_t(short_read, 0) == cookie);
    assert(read_entries(short_read, 25, 0) == 25);
    check_entry(short_read);
    assert(uvwasi_serdes_read_uint64_t(short_read, 0) == cookie);
    assert(short_read[24] == first[24]);

    assert(read_entries(resumed, 64, cookie) == 29);
    check_entry(resumed);
    const uint8_t *a = first + 24, *b = resumed + 24;
    assert((memcmp(a, "alpha", 5) == 0 && memcmp(b, "bravo", 5) == 0) ||
           (memcmp(a, "bravo", 5) == 0 && memcmp(b, "alpha", 5) == 0));
    assert(read_entries(short_read, 64, uvwasi_serdes_read_uint64_t(resumed, 0)) == 0);
    puts("fd_readdir: truncated name, cookie resume, EOF");
}
