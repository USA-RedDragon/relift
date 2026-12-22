#include <assert.h>
#include <stdbool.h>
#include <stdlib.h>

static void *fixture_calloc(size_t n, size_t size);
static void fixture_free(void *p);
#define calloc fixture_calloc
#define free fixture_free
#include "../wasi.c"
#undef free
#undef calloc

static unsigned allocations, frees, calls;
static bool oom;
static uvwasi_errno_t io_error;
static uint8_t memory[512];
static uint64_t args[5];
static rl_ctx ctx = {.fp = args, .mem_size = sizeof memory};

static void *fixture_calloc(size_t n, size_t size)
{
    allocations++;
    return oom ? NULL : calloc(n, size);
}

static void fixture_free(void *p)
{
    if (p)
        frees++;
    free(p);
}

uvwasi_errno_t uvwasi_fd_read(uvwasi_t *w, uvwasi_fd_t fd, const uvwasi_iovec_t *v, uvwasi_size_t n, uvwasi_size_t *done)
{
    assert(w == &g_wasi && fd == 1 && n == args[2]);
    calls++;
    for (uint32_t i = 0; i < n; i++) {
        assert(v[i].buf == memory + 256 + i && v[i].buf_len == 1);
        *(uint8_t *)v[i].buf = (uint8_t)(n - i);
    }
    *done = n;
    return io_error;
}

uvwasi_errno_t uvwasi_fd_write(uvwasi_t *w, uvwasi_fd_t fd, const uvwasi_ciovec_t *v, uvwasi_size_t n, uvwasi_size_t *done)
{
    assert(w == &g_wasi && fd == 1 && n == args[2]);
    calls++;
    for (uint32_t i = 0; i < n; i++) {
        assert(v[i].buf == memory + 256 + i && v[i].buf_len == 1);
        assert(*(const uint8_t *)v[i].buf == i);
    }
    *done = n;
    return io_error;
}

uvwasi_errno_t uvwasi_fd_pread(uvwasi_t *w, uvwasi_fd_t fd, const uvwasi_iovec_t *v, uvwasi_size_t n,
                              uvwasi_filesize_t off, uvwasi_size_t *done)
{
    assert(off == 0x100000002ull);
    return uvwasi_fd_read(w, fd, v, n, done);
}

uvwasi_errno_t uvwasi_fd_pwrite(uvwasi_t *w, uvwasi_fd_t fd, const uvwasi_ciovec_t *v, uvwasi_size_t n,
                               uvwasi_filesize_t off, uvwasi_size_t *done)
{
    assert(off == 0x100000002ull);
    return uvwasi_fd_write(w, fd, v, n, done);
}

static void setup(uint32_t n, bool positional)
{
    args[0] = 1;
    args[1] = 32;
    args[2] = n;
    args[3] = positional ? 0x100000002ull : 16;
    args[4] = 16;
    for (uint32_t i = 0; i < n; i++) {
        uvwasi_serdes_write_uint32_t(memory, 32 + 8 * i, 256 + i);
        uvwasi_serdes_write_uint32_t(memory, 36 + 8 * i, 1);
        memory[256 + i] = (uint8_t)i;
    }
    uvwasi_serdes_write_uint32_t(memory, 16, UINT32_MAX);
    allocations = frees = calls = 0;
    oom = false;
    io_error = UVWASI_ESUCCESS;
}

int main(void)
{
    const uint32_t counts[] = {0, 2, 8, 9};
    for (unsigned write = 0; write < 2; write++) {
        for (unsigned pos = 0; pos < 2; pos++) {
            for (size_t i = 0; i < sizeof counts / sizeof counts[0]; i++) {
                uint32_t count = counts[i];
                setup(count, pos);
                oom = count <= 8;
                assert(transfer(&ctx, memory, write, pos) == UVWASI_ESUCCESS);
                assert(allocations == (count > 8) && frees == allocations && calls == 1);
                assert(uvwasi_serdes_read_uint32_t(memory, 16) == count);
                if (!write && count)
                    assert(memory[256 + count - 1] == 1);
            }
        }
        setup(9, false);
        oom = true;
        assert(transfer(&ctx, memory, write, false) == UVWASI_ENOMEM);
        assert(allocations == 1 && frees == 0 && calls == 0);
        setup(9, false);
        io_error = UVWASI_EIO;
        assert(transfer(&ctx, memory, write, false) == UVWASI_EIO);
        assert(allocations == 1 && frees == 1 && calls == 1);
        assert(uvwasi_serdes_read_uint32_t(memory, 16) == UINT32_MAX);
        setup(9, false);
        args[3] = sizeof memory - 3;
        assert(transfer(&ctx, memory, write, false) == UVWASI_EFAULT);
        assert(allocations == 0 && calls == 0);
        setup(9, false);
        args[2] = UINT32_MAX;
        assert(transfer(&ctx, memory, write, false) == UVWASI_EFAULT);
        assert(allocations == 0 && calls == 0);
        setup(9, false);
        uvwasi_serdes_write_uint32_t(memory, 32, sizeof memory);
        assert(transfer(&ctx, memory, write, false) == UVWASI_EOVERFLOW);
        assert(allocations == 1 && frees == 1 && calls == 0);
    }
    puts("WASI iovec transfer checks passed");
    return 0;
}
