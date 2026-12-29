#include <orbis/libkernel.h>
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

extern int relift_test_main(const char *) __attribute__((weak));
static _Alignas(65536) uint32_t mem[16384];
static int mode, calls, ticks, unmapped, released;
static const char *dir;

int ps_open(const char *path, int flags, ...)
{
    char target[128];
    snprintf(target, sizeof target, "%s/zero-control.txt", dir);
    assert(!strcmp(path, target) && flags == 0xa01);
    return open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
}
int64_t sceKernelGetDirectMemorySize(void) { return sizeof mem; }
int sceKernelAllocateDirectMemory(int64_t start, int64_t end, size_t n, size_t align, int type, int64_t *out)
{
    assert(!start && end == sizeof mem && n == sizeof mem && align == n && type == 3);
    *out = 0;
    return 0;
}
int sceKernelMapDirectMemory(void **addr, size_t n, int prot, int flags, int64_t start, size_t align)
{
    assert(!start && !flags && prot == 0x33 && n == sizeof mem && align == n);
    *addr = mem;
    return 0;
}
int sceKernelMunmap(void *p, size_t n) { assert(p == mem && n == sizeof mem); ++unmapped; return 0; }
int sceKernelReleaseDirectMemory(int64_t start, size_t n) { assert(!start && n == sizeof mem); ++released; return 0; }
int sceKernelUsleep(unsigned us) { assert(us == 1000); ++ticks; return 0; }
int ps_clock(int id, long *ts) { assert(id == 4); ts[0] = ticks / 1000; ts[1] = ticks % 1000 * 1000000; return 0; }
uint32_t sceGnmDrawInitDefaultHardwareState350(uint32_t *p, uint32_t n) { assert(p == mem && n == 256); return 1; }
int sceGnmSubmitDone(void) { return mode == 4; }
int sceGnmSubmitCommandBuffers(uint32_t count, void *const *cmd, uint32_t *bytes, void *const *ccb, uint32_t *sizes)
{
    assert(count == 1 && *cmd == mem && !ccb && !sizes && ++calls == 1);
    assert(mem[20] == 0xc0031502 && mem[25] == 0xc0004600 && mem[26] == 0x407);
    assert(*bytes == 132 && mem[1] == 0xc0037602 && mem[27] == 0xc0044700 && mem[28] == 0x38504);
    assert(mem[30] == (0x40000000u | (uint32_t)((uintptr_t)(mem + 12288) >> 32)));
    assert(mem[16] == (uint32_t)(uintptr_t)(mem + 8192) && mem[18] == 4);
    const uint32_t control[] = {0x7e0202ff, 0x12345678, 0xe0700000, 0x80000100, 0xbf8c0000, 0xbf810000};
    assert(!memcmp(mem + 4096, control, sizeof control));
    if (mode == 2) return -1;
    if (mode != 3) {
        mem[8192] = mode == 1 ? 0x12345679 : 0x12345678;
        if (mode == 5) mem[8193] = 0;
        mem[12288] = 1;
    }
    return 0;
}
int main(void)
{
    if (!relift_test_main) { puts("missing compute control"); return 1; }
    const char *paths[] = {"good", "wrong", "failed", "timeout", "done", "guard"};
    const int want[] = {0, 6, 4, 5, 14, 6};
    for (mode = 0; mode < 6; ++mode) {
        dir = paths[mode];
        ticks = calls = unmapped = released = 0;
        assert(relift_test_main(dir) == want[mode]);
        assert(calls == 1 && ticks == (mode == 3 ? 2000 : 0));
        assert(unmapped == (want[mode] == 0) && released == unmapped);
    }
    puts("control ABI: one dispatch; mismatch, failure, timeout, done, guard stops verified");
}
