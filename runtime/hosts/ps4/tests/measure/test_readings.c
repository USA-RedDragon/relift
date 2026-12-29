#include <orbis/libkernel.h>
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

extern int relift_test_main(const char *) __attribute__((weak));
static _Alignas(65536) uint32_t mem[16384];
static unsigned groups;
static const char *prefix;
static int mode, calls, ticks, unmapped, released;
static const char *dir;

int ps_open(const char *path, int flags, ...)
{
    char target[128], progress[128];
    snprintf(progress, sizeof progress, "%s/%s-status.txt", dir, prefix);
    snprintf(target, sizeof target, "%s/%s-results.txt", dir, prefix);
    assert((!strcmp(path, target) || !strcmp(path, progress)) && flags == 0xa01);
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
int sceGnmSubmitDone(void) { return mode == 4 && calls == 3; }
int sceGnmSubmitCommandBuffers(uint32_t count, void *const *cmd, uint32_t *bytes, void *const *ccb, uint32_t *sizes)
{
    assert(count == 1 && *cmd == mem && !ccb && !sizes && (unsigned)++calls <= groups);
    unsigned g = (unsigned)calls - 1;
    static uint32_t snapshot[4096];
    if (!g) memcpy(snapshot, mem + 4096, sizeof snapshot);
    assert(!memcmp(snapshot, mem + 4096, sizeof snapshot));
    uint32_t *program = mem + 4096 + 128 * g;
    assert(mem[8] == (uint32_t)((uintptr_t)program >> 8) && mem[9] == 0);
    unsigned step = groups == 8 ? 14 : 11;
    unsigned end = 6 + 8 * step;
    for (unsigned j = 0; j < groups; ++j) {
        uint32_t *p = mem + 4096 + j * 128;
        assert(p[1] == 0x61420000 + j && p[2] == 0xe0700020);
        assert(p[end] == 0x62430000 + j && p[end + 1] == 0xe0700024);
        for (unsigned k = end + 4; k < 128; ++k) assert(p[k] == 0xbf810000);
    }
    const uint32_t sync[] = {0xc0034300, 0x28000000, 0xffffffff, 0, 10};
    assert(!memcmp(mem + 20, sync, sizeof sync));
    assert(mem[25] == 0xc0031502 && mem[30] == 0xc0004600 && mem[31] == 0x407);
    assert(*bytes == 152 && mem[1] == 0xc0037602 && mem[32] == 0xc0044700 && mem[33] == 0x38504);
    assert(mem[35] == (0x40000000u | (uint32_t)((uintptr_t)(mem + 12288) >> 32)));
    assert(mem[16] == (uint32_t)(uintptr_t)(mem + 8192) && mem[18] == 40);
    if (!mode) {
        FILE *dump = fopen("slots.bin", "ab");
        assert(dump && fwrite(program, 4, 128, dump) == 128 && !fclose(dump));
    }
    char name[128];
    snprintf(name, sizeof name, "%s/%s-results.txt", dir, prefix);
    FILE *input = fopen(name, "rb");
    assert(input && !fseek(input, 0, SEEK_END) && ftell(input) == 8 * 117 * g);
    fclose(input);
    for (unsigned i = 0; i < 8; ++i) {
        assert(program[5 + step * (i + 1) - 3] == 0xe0700000 + 4 * i);
        mem[8192 + i] = i == 0 && groups == 16 ? (g & 1 ? 0x800000 : 0x80800000) : 0;
        if (groups == 8) mem[8192 + i] = i != 1;
        if (!i && groups == 30) {
            assert(program[6] == 0x3f800000 && program[8] == 0x40000000 && program[10] == 0x3f800000);
            assert(program[11] == 0xd2a00000 && program[12] == 0x040e0501);
            mem[8192] = 0x40000000;
        }
        if (!i && groups == 7) {
            const uint32_t baseline[] = {0, 0xbf000000, 0xbe800000, 0x40000000, 0, 0, 0x40000000};
            mem[8192] = baseline[g];
        }
    }
    mem[8200] = program[1];
    mem[8201] = program[end];
    if (calls == 3) {
        if (mode == 1) mem[8192] = 123;
        if (mode == 2) return 1;
        if (mode == 3) return 0;
        if (mode == 5) mem[8201] = 0;
        if (mode == 7) mem[8200] = 0x47525001;
        if (mode == 6) mem[8194] = 0xa5a55a5a;
    }
    mem[12288] = 1;
    return 0;
}
int main(int argc, char **argv)
{
    assert(argc == 2);
    prefix = argv[1];
    groups = !strcmp(prefix, "scale") ? 16 : !strcmp(prefix, "vectors") ? 7 : !strcmp(prefix, "unordered") ? 8 : 30;
    if (!relift_test_main) { puts("missing group collector"); return 1; }
    const char *paths[] = {"good", "wrong", "failed", "timeout", "done", "guard", "unwritten", "marker"};
    const int want[] = {0, 0, 4, 5, 14, 6, 7, 6};
    for (mode = 0; mode < 8; ++mode) {
        dir = paths[mode];
        ticks = calls = unmapped = released = 0;
        assert(relift_test_main(dir) == want[mode]);
        assert((unsigned)calls == (mode < 2 ? groups : 3));
        assert(ticks == (mode == 3 ? 2000 : 0));
        assert(unmapped == (want[mode] == 0) && released == unmapped);
    }
    puts("Immutable groups; prior records visible before next dispatch; stop after group 3 fault");
}
