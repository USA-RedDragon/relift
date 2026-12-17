/** Standalone: link the real byte writers with range-recording observers. */
#include "nvn_priv.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

hos_process hos;
static uint8_t bytes[8192];
uint8_t *rl_mem_base(void) { return hos.vm.base; }
static unsigned overwrite, stride, dirty;
static uint64_t at, width;
static void record(unsigned *count, uint64_t a, uint64_t n)
{
    assert(a == at && n == width);
    ++*count;
}
void nvn_counters_overwrite(uint64_t a, uint64_t n) { record(&overwrite, a, n); }
void nvn_xfb_stride_written(uint64_t a, uint64_t n) { record(&stride, a, n); }
void rl_dirty_mark_vm(const rl_vm *vm, uint64_t a, uint64_t n)
{
    assert(vm == &hos.vm);
    record(&dirty, a, n);
}
void nvn_watch_wrote(uint64_t a, uint64_t n, bool before) { (void)a; (void)n; (void)before; }
void nvn_mirror_wrote(uint64_t a, uint64_t n) { (void)a; (void)n; }
void nvn_mirror_supersede(uint64_t a, uint64_t n) { assert(0); }
void nvn_track_write_range(uint64_t a, uint64_t n) { assert(0); }

static void check(const char *op, unsigned expected)
{
    if (overwrite != expected || stride != expected || dirty != expected)
        fprintf(stderr, "%s at %llu width %llu: overwrite=%u stride=%u dirty=%u\n", op,
                (unsigned long long)at, (unsigned long long)width, overwrite, stride, dirty);
    assert(overwrite == expected && stride == expected && dirty == expected);
    overwrite = stride = dirty = 0;
}

int main(void)
{
    hos.vm.base = bytes;
    hos.vm.size = sizeof bytes;
    const uint64_t offsets[] = {0, 1, 4096, sizeof bytes - 1};
    const uint64_t value = UINT64_C(0x5555555555555555);
    for (unsigned i = 0; i < 4; ++i) {
        at = offsets[i];
        nvn_guest_view view = nvn_guest(bytes + at);
#define WRITE(n, op) do {                                  \
            width = (n);                                   \
            memset(bytes, 0, sizeof bytes);                 \
            op;                                            \
            check(#op, 1);                                 \
            assert(!memcmp(bytes + at, &value, width));     \
        } while (0)
        WRITE(1, nvn_st8(view, 0, 0x55));
        WRITE(1, nvn_copy(view, 0, &value, 1));
        WRITE(1, nvn_fill(view, 0, 0x55, 1));
        nvn_wrote(view, 0, 1);
        check("wrote", 1);
        nvn_mark_dirty(view, 0, 1);
        assert(!overwrite && !stride && dirty == 1);
        dirty = 0;
        if (at == sizeof bytes - 1) {
            /* Wider writes may end at the last byte, but not start there. */
            view = nvn_guest(bytes + 1);
            at = sizeof bytes - 2;
            WRITE(2, nvn_st16(view, at - 1, 0x5555));
            at = sizeof bytes - 4;
            WRITE(4, nvn_st32(view, at - 1, 0x55555555));
            at = sizeof bytes - 8;
            WRITE(8, nvn_st64(view, at - 1, value));
            continue;
        }
        WRITE(2, nvn_st16(view, 0, 0x5555));
        WRITE(4, nvn_st32(view, 0, 0x55555555));
        WRITE(8, nvn_st64(view, 0, value));
        ++at;
        WRITE(8, nvn_copy(view, 1, &value, 8));
        WRITE(8, nvn_fill(view, 1, 0x55, 8));
#undef WRITE
    }
    nvn_guest_view tail = nvn_guest(bytes + sizeof bytes - 1);
    memset(bytes, 0, sizeof bytes);
    nvn_st8(tail, 1, 1);
    nvn_st16(tail, 0, 1);
    nvn_st32(tail, 0, 1);
    nvn_st64(tail, 0, 1);
    nvn_copy(tail, UINT64_MAX, &value, 1);
    nvn_fill(tail, 0, 1, SIZE_MAX);
    nvn_wrote(tail, 1, 1);
    nvn_mark_dirty(tail, UINT64_MAX, 1);
    nvn_st8((nvn_guest_view){ UINT64_MAX }, 1, 1);
    uint8_t host = 0;
    nvn_st8(nvn_guest(&host), 0, 1);
    assert(!host);
    check("invalid ranges", 0);
    for (size_t i = 0; i < sizeof bytes; ++i)
        assert(!bytes[i]);
    puts("guest ranges passed");
}