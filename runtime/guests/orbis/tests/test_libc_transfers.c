#include "orbis_int.h"
#include "hle_handlers.h"
#include "runner.h"

#include <setjmp.h>
#include <string.h>

static uint8_t expected[3 * RL_ORBIS_PAGE], actual[3 * RL_ORBIS_PAGE];

static void pattern(uint8_t *out, size_t n)
{
    for (size_t i = 0; i < n; ++i)
        out[i] = (uint8_t)(7 * i + i / 127);
}

typedef struct watched_transfer {
    uint64_t dst, length, next;
    unsigned calls;
    bool contiguous;
} watched_transfer;

static watched_transfer watch;

static void note_transfer(uint64_t addr, uint64_t len, int content)
{
    if (content == RL_VM_KEEP && addr >= watch.dst && addr - watch.dst < watch.length) {
        watch.calls++;
        if (addr != watch.next || len > watch.dst + watch.length - addr)
            watch.contiguous = false;
        watch.next = addr + len;
    }
}

static void finish_transfer(void) {}
static const rl_vm_change_hook transfer_hook = { note_transfer, finish_transfer };

TEST(orbis_libc_transfer_chunks_preserve_exact_page_crossing_edges)
{
    CHECK_EQ(rl_orbis_init(NULL), 0);
    const uint64_t src = rl_orbis_kernel_alloc(sizeof expected);
    const uint64_t dst = rl_orbis_kernel_alloc(sizeof expected);
    CHECK(src && dst);
    const size_t edge = RL_ORBIS_PAGE - 17;
    const size_t lengths[] = { 0, 1, 4095, 4096, RL_ORBIS_PAGE, RL_ORBIS_PAGE + 1 };
    pattern(expected, sizeof expected);
    CHECK(rl_orbis_write(src, expected, sizeof expected));
    rl_vm *vm = rl_orbis_vm();
    const rl_vm_change_hook *old_hook = __atomic_load_n(&vm->change_hook, __ATOMIC_ACQUIRE);
    for (unsigned fill = 0; fill < 2; ++fill) {
        for (size_t j = 0; j < sizeof lengths / sizeof lengths[0]; ++j) {
            const size_t n = lengths[j], chunk = n < 4096 ? 256 : RL_ORBIS_PAGE;
            memset(actual, 0x22, sizeof actual);
            CHECK(rl_orbis_write(dst, actual, sizeof actual));
            rl_orbis_call k = { .a = { dst + edge, fill ? 0x173 : src + edge, n } };
            watch = (watched_transfer){ dst + edge, n, dst + edge, 0, true };
            __atomic_store_n(&vm->change_hook, &transfer_hook, __ATOMIC_RELEASE);
            uint64_t result = fill ? h_memset(&k) : h_memcpy(&k);
            __atomic_store_n(&vm->change_hook, old_hook, __ATOMIC_RELEASE);
            CHECK_EQ(result, dst + edge);
            CHECK(watch.contiguous);
            CHECK_EQ(watch.next, dst + edge + n);
            CHECK(rl_orbis_read(dst, actual, sizeof actual));
            for (size_t i = 0; i < sizeof actual; ++i) {
                uint8_t want = i >= edge && i - edge < n ? fill ? 0x73 : expected[i] : 0x22;
                CHECK_EQ(actual[i], want);
            }
            CHECK_EQ(watch.calls, (n + chunk - 1) / chunk);
        }
    }
}

static jmp_buf transfer_stop;
static bool inaccessible_stop;

static void catch_transfer_stop(const char *kind, const char *text)
{
    inaccessible_stop = !strcmp(kind, "orbis-libc") && strstr(text, "inaccessible guest byte range") != NULL;
    longjmp(transfer_stop, 1);
}

static void inaccessible_middle(unsigned op)
{
    CHECK_EQ(rl_orbis_init(NULL), 0);
    const uint64_t src = rl_orbis_kernel_alloc(sizeof expected);
    const uint64_t dst = rl_orbis_kernel_alloc(sizeof expected);
    CHECK(src && dst);
    memset(expected, 0xa7, sizeof expected);
    memset(actual, 0x31, sizeof actual);
    CHECK(rl_orbis_write(src, actual, sizeof actual));
    CHECK(rl_orbis_write(dst, expected, sizeof expected));
    CHECK_EQ(rl_orbis_protect((op ? dst : src) + RL_ORBIS_PAGE, RL_ORBIS_PAGE,
                              op ? RL_ORBIS_PROT_READ : 0), 0);
    inaccessible_stop = false;
    rl_orbis_set_stop_hook(catch_transfer_stop);
    if (setjmp(transfer_stop) == 0) {
        rl_orbis_call k = { .a = { dst, op == 2 ? 0x51 : src, sizeof expected } };
        if (op == 2)
            (void)h_memset(&k);
        else
            (void)h_memcpy(&k);
    }
    rl_orbis_set_stop_hook(NULL);
    CHECK(inaccessible_stop);
    CHECK(rl_orbis_read(dst, actual, sizeof actual));
    CHECK(memcmp(actual, expected, sizeof actual) == 0);
}

TEST(orbis_libc_transfer_stops_before_writing_on_inaccessible_middle_pages)
{
    for (unsigned op = 0; op < 3; ++op)
        inaccessible_middle(op);
}

static void legacy_overlap(uint64_t src, uint64_t dst, uint64_t readback, size_t from, size_t to)
{
    const size_t length = 8192;
    const size_t sample = length + 64;
    pattern(expected, sample);
    CHECK(rl_orbis_write(readback, expected, sample));
    uint8_t chunk[256];
    for (size_t i = 0; i < length; i += sizeof chunk) {
        memcpy(chunk, expected + from + i, sizeof chunk);
        memcpy(expected + to + i, chunk, sizeof chunk);
    }
    rl_orbis_call k = { .a = { dst + to, src + from, length } };
    CHECK_EQ(h_memcpy(&k), dst + to);
    CHECK(rl_orbis_read(readback, actual, sample));
    CHECK(memcmp(expected, actual, sample) == 0);
}

TEST(orbis_libc_transfer_preserves_legacy_overlap_order)
{
    CHECK_EQ(rl_orbis_init(NULL), 0);
    const uint64_t addr = rl_orbis_kernel_alloc(RL_ORBIS_PAGE);
    CHECK(addr != 0);
    legacy_overlap(addr, addr, addr, 0, 13);
    legacy_overlap(addr, addr, addr, 13, 0);
    legacy_overlap(addr, addr, addr, 13, 13);
}

TEST(orbis_libc_transfer_preserves_overlap_through_direct_memory_aliases)
{
    CHECK_EQ(rl_orbis_init(NULL), 0);
    const uint64_t io = rl_orbis_kernel_alloc(RL_ORBIS_PAGE);
    CHECK(io != 0);
    CHECK_EQ(rl_orbis_direct_allocate(0, 4 * RL_ORBIS_PAGE, RL_ORBIS_PAGE, RL_ORBIS_PAGE, RL_ORBIS_DIRECT_CACHED_SHARED, io), 0);
    const uint64_t offset = rl_orbis_ld64(io);
    CHECK_EQ(rl_orbis_direct_map(io + 8, RL_ORBIS_PAGE, 3, false, offset, RL_ORBIS_PAGE), 0);
    CHECK_EQ(rl_orbis_direct_map(io + 16, RL_ORBIS_PAGE, 3, false, offset, RL_ORBIS_PAGE), 0);
    const uint64_t src = rl_orbis_ld64(io + 8), dst = rl_orbis_ld64(io + 16);
    CHECK(src && dst && src != dst);
    legacy_overlap(src, dst, src, 0, 13);
    CHECK_EQ(rl_orbis_munmap(src, RL_ORBIS_PAGE), 0);
    CHECK_EQ(rl_orbis_munmap(dst, RL_ORBIS_PAGE), 0);
    CHECK_EQ(rl_orbis_direct_release(offset, RL_ORBIS_PAGE), 0);
}
