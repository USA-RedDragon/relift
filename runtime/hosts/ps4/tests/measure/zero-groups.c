#include "dispatch.h"

static const uint32_t cases[][3] = {
    {0x103,0x80000000,0x80000000}, {0x104,0x80000000,0},
    {0x105,0,0x80000000}, {0x108,0x80000000,0x3f800000},
    {0x10d,0x80000000,0x3f800000}, {0x10e,0x80000000,0xbf800000},
    {0x10f,0x80000000,0x3f800000}, {0x110,0x80000000,0xbf800000},
    {0x1a1,0x80000000,0}, {0x1a2,0x80000000,0},
    {0x1a3,0x80000000,0}, {0x1a4,0x80000000,0}
};

static size_t group_words(unsigned group, uint32_t *p, size_t count) {
    if (group >= 12 || count < 55 || !p) return 0;
    const uint32_t *row = cases[group];
    uint32_t *start = p;
    *p++ = 0x7e0202ff;
    *p++ = 0x47525000u + group;
    *p++ = 0xe0700020;
    *p++ = 0x80000100;
    *p++ = 0xbf8c0000;
    *p++ = 0x7e0202ff;
    *p++ = row[1];
    *p++ = 0x7e0402ff;
    *p++ = row[2];
    for (uint32_t mode = 0; mode < 8; ++mode) {
        *p++ = 0xd0000003 | (row[0] << 17) | ((mode >> 2) << 11);
        *p++ = (group < 8 ? 0x20501u : 0x101u) | ((mode & 3) << 27);
        *p++ = 0xe0700000 | (mode << 2);
        *p++ = 0x80000300;
        *p++ = 0xbf8c0000;
    }
    *p++ = 0x7e0202ff;
    *p++ = 0x12345678u + group;
    *p++ = 0xe0700024;
    *p++ = 0x80000100;
    *p++ = 0xbf8c0000;
    *p++ = 0xbf810000;
    return (size_t)(p - start);
}

static int record(int fd, const uint32_t *v, unsigned count) {
    char line[90];
    size_t n=0;
    for (unsigned i=0;i<count;i++) {
        for (int j=28;j>=0;j-=4) line[n++]="0123456789abcdef"[(v[i]>>j)&15];
        line[n++]=i+1==count?'\n':' ';
    }
    return write(fd,line,n)==(long)n ? 0 : 1;
}

static int collect(int fd, int results, uint32_t *base, int *busy)
{
    volatile uint32_t *out = base + 8192;
    uint32_t *programs = base + 4096;
    for (unsigned i = 0; i < 4095; ++i) programs[i] = 0xbf810000;
    for (unsigned g = 0; g < 12; ++g)
        if (group_words(g, programs + g * 256, 256) != 55) return 2;
    for (unsigned g = 0; g < 12; ++g) {
        int rc = dispatch(fd, base, programs + g * 256, 10, 0x47525000 + g, 0x12345678 + g, busy);
        if (rc) return rc;
        for (unsigned i = 0; i < 8; ++i) {
            const uint32_t *c = cases[g];
            uint32_t row[] = {g * 8 + i, c[0], c[1], c[2], i % 4, i / 4, out[8], out[9], out[i]};
            if (record(results, row, 9)) return 8;
        }
        if (line(fd, "saved\n")) return 8;
    }
    return 0;
}

__attribute__((visibility("default"))) int relift_test_main(const char *outdir)
{
    static const char log[] = "/zero-status.txt";
    static const char name[] = "/zero-results.txt";
    int fd = result_fd(outdir, log, sizeof log);
    if (fd < 0) return 1;
    int results = result_fd(outdir, name, sizeof name);
    if (results < 0) return finish(fd, 1);
    int rc = measure(fd, results, collect);
    uint32_t end[] = {0x454e4421, (uint32_t)rc};
    if (record(results, end, 2)) rc = 12;
    if (close(results)) rc = 13;
    return finish(fd, rc);
}
