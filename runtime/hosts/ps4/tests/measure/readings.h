_Static_assert(GROUPS * 128 < 4095, "programs end before lower guard");
_Static_assert(8192 + 10 < 12288, "upper guard precedes label");
_Static_assert(12288 + 2 <= 16384, "label in allocation");

#ifndef CUSTOM_PROGRAM
static void program(unsigned g, uint32_t *p)
{
    *p++ = 0x7e0202ff;
    *p++ = 0x61420000 + g;
    *p++ = 0xe0700020;
    *p++ = 0x80000100;
    *p++ = 0xbf8c0000;
    for (unsigned i = 0; i < 8; ++i) {
        uint32_t c[5];
        inputs(g, i, c);
        for (unsigned j = 1; j <= 3; ++j) {
            *p++ = 0x7e0002ff | (j << 17);
            *p++ = c[j];
        }
        if (c[0] == 0x20) {
            *p++ = 0x7e004101;
            *p++ = 0xbf800000;
        } else {
            *p++ = 0xd0000000 | (c[0] << 17) | ((c[4] >> 2) << 11);
            uint32_t regs = c[0] == 0x1a0 ? 0x101 : c[0] < 0x144 ? 0x20501 : 0x40e0501;
            *p++ = regs | ((c[4] & 3) << 27);
        }
        *p++ = 0xe0700000 | (i << 2);
        *p++ = 0x80000000;
        *p++ = 0xbf8c0000;
    }
    *p++ = 0x7e0202ff;
    *p++ = 0x62430000 + g;
    *p++ = 0xe0700024;
    *p++ = 0x80000100;
    *p++ = 0xbf8c0000;
    *p = 0xbf810000;
}

#endif

static int record(int fd, const uint32_t *v, unsigned count) {
    char line[117];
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
    for (unsigned g = 0; g < GROUPS; ++g) program(g, programs + g * 128);
    for (unsigned g = 0; g < GROUPS; ++g) {
        int rc = dispatch(fd, base, programs + g * 128, 10, 0x61420000 + g, 0x62430000 + g, busy);
        if (rc) return rc;
        for (unsigned i = 0; i < 8; ++i) {
            uint32_t row[13] = {g * 8 + i};
            inputs(g, i, row + 1);
            row[6] = out[8];
            row[7] = out[9];
            row[8] = out[-1];
            row[9] = out[10];
            row[10] = out[i];
            row[11] = ~row[10];
            row[12] = GROUPS;
            if (record(results, row, 13)) return 8;
        }
        if (line(fd, "saved\n")) return 8;
    }
    return 0;
}

__attribute__((visibility("default"))) int relift_test_main(const char *outdir)
{
    static const char log[] = "/" PREFIX "-status.txt";
    static const char name[] = "/" PREFIX "-results.txt";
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
