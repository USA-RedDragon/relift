/** Standalone: link the real byte writers and dirty-page tracker with range-recording observers. */
#include "../../nvn/tests/nvn_test_vm.h"
#include "nvn_priv.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

hos_process hos;
static uint8_t bytes[2 * RL_DIRTY_PAGE], marks[sizeof bytes / RL_DIRTY_PAGE];
uint8_t *rl_mem_base(void) { return hos.vm.base; }
static unsigned overwrite, stride, mark_failures;
static uint64_t at, width;
static void record(unsigned *count, uint64_t a, uint64_t n)
{
    assert(a == at && n == width);
    ++*count;
}
void nvn_counters_overwrite(uint64_t a, uint64_t n) { record(&overwrite, a, n); }
void nvn_xfb_stride_written(uint64_t a, uint64_t n) { record(&stride, a, n); }
void nvn_watch_wrote(uint64_t a, uint64_t n, bool before) { (void)a; (void)n; (void)before; }
void nvn_mirror_wrote(uint64_t a, uint64_t n) { (void)a; (void)n; }
void nvn_mirror_supersede(uint64_t a, uint64_t n) { assert(0); }
void nvn_track_write_range(uint64_t a, uint64_t n) { assert(0); }

static void check_marks(const char *op, bool expected)
{
    rl_dirty_run run;
    size_t count = rl_dirty_take(&hos.vm, 0, sizeof bytes, &run, 1, NULL);
    uint64_t lo = at / RL_DIRTY_PAGE * RL_DIRTY_PAGE;
    uint64_t hi = ((at + width - 1) / RL_DIRTY_PAGE + 1) * RL_DIRTY_PAGE;
    if (count != (size_t)expected || (expected && (run.addr != lo || run.size != hi - lo))) {
        fprintf(stderr, "%s at %llu width %llu: unexpected write marks (%zu runs)\n", op,
                (unsigned long long)at, (unsigned long long)width, count);
        ++mark_failures;
    }
}

static void check(const char *op, unsigned expected)
{
    check_marks(op, expected != 0);
    if (overwrite != expected || stride != expected)
        fprintf(stderr, "%s at %llu width %llu: overwrite=%u stride=%u\n", op,
                (unsigned long long)at, (unsigned long long)width, overwrite, stride);
    assert(overwrite == expected && stride == expected);
    overwrite = stride = 0;
}

int main(void)
{
    nvn_test_guest_memory(bytes, sizeof bytes);
    hos.vm.dirty = marks;
    rl_dirty_test_rule(RL_DIRTY_ORDERED);
    const uint64_t offsets[] = {0, 1, RL_DIRTY_PAGE - 1, RL_DIRTY_PAGE, sizeof bytes - 1};
    const uint64_t value = UINT64_C(0x5555555555555555);
    for (size_t i = 0; i < sizeof offsets / sizeof offsets[0]; ++i) {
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
        assert(!overwrite && !stride);
        check_marks("mark_dirty", true);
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
        WRITE(8, nvn_copy(view, 0, &value, 8));
        WRITE(8, nvn_fill(view, 0, 0x55, 8));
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
    assert(!mark_failures);
    puts("guest ranges passed");
}