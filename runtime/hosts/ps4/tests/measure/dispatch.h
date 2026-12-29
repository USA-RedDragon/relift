#include <orbis/libkernel.h>

extern int open(const char *,int,...);
extern long write(int,const void *,size_t);
extern int close(int);
extern uint32_t sceGnmDrawInitDefaultHardwareState350(uint32_t *,uint32_t);
extern int sceGnmSubmitCommandBuffers(uint32_t,void *const *,uint32_t *,void *const *,uint32_t *);
extern int sceGnmSubmitDone(void);
extern int clock_gettime(int, long *);

static int result_fd(const char *outdir, const char *name, size_t length)
{
    char path[512];
    size_t n = 0;
    if (!outdir || !*outdir)
        return -1;
    while (outdir[n]) {
        if (n >= sizeof path - length)
            return -1;
        path[n] = outdir[n];
        ++n;
    }
    for (size_t i = 0; i < length; ++i)
        path[n + i] = name[i];
    return open(path, 0xa01, 0600);
}

static int line(int fd, const char *text)
{
    size_t size = 0;
    while (text[size]) ++size;
    return write(fd, text, size) == (long)size ? 0 : 8;
}

static int finish(int fd, int rc)
{
    const char *const names[] = {
        "ok\n", "open\n", "program\n", "init\n", "submit-failed\n", "timeout\n",
        "guard-or-control\n", "unwritten\n", "write\n", "memory\n", "unmap\n",
        "release\n", "footer\n", "close\n", "submit-done-failed\n", "clock\n"
    };
    if (line(fd, names[rc])) rc = 12;
    if (close(fd)) rc = 13;
    return rc;
}

static int dispatch(int fd, uint32_t *base, const uint32_t *shader, unsigned words, uint32_t marker, uint32_t answer, int *busy)
{
    volatile uint32_t *out = base + 8192;
    volatile uint64_t *done = (volatile uint64_t *)(base + 12288);
    const uint32_t guard = 0xa5a55a5a;
    out[-1] = guard;
    for (unsigned i = 0; i <= words; ++i) out[i] = guard;
    *done = 0;
    uint32_t used=sceGnmDrawInitDefaultHardwareState350(base,256);
    if (!used || used>256) return 3;
    uint32_t *p=base+used;
    *p++=0xc0037602; *p++=0x207; *p++=1; *p++=1; *p++=1;
    *p++=0xc0027602; *p++=0x20c; *p++=(uintptr_t)shader>>8; *p++=(uintptr_t)shader>>40;
    *p++=0xc0027602; *p++=0x212; *p++=0x40; *p++=8;
    *p++=0xc0047602; *p++=0x240; *p++=(uintptr_t)out; *p++=(uintptr_t)out>>32;
    *p++=words * 4; *p++=0x77fac;
    if (marker) {
        *p++=0xc0034300; *p++=0x28000000; *p++=0xffffffff; *p++=0; *p++=10;
    }
    *p++=0xc0031502; *p++=1; *p++=1; *p++=1; *p++=1;
    *p++=0xc0004600; *p++=0x407;
    *p++=0xc0044700; *p++=0x38504; *p++=(uintptr_t)done;
    *p++=0x40000000 | (uint32_t)((uintptr_t)done>>32); *p++=1; *p++=0;
    uint32_t bytes=(uint32_t)(p-base)*4;
    void *addr=base;
    __asm__ volatile("sfence" ::: "memory");
    if (line(fd, "pending\n")) return 8;
    long start[2], now[2];
    if (clock_gettime(4, start)) return 15;
    *busy = 1;
    if (sceGnmSubmitCommandBuffers(1, &addr, &bytes, NULL, NULL)) return 4;
    int status = sceGnmSubmitDone();
    for (unsigned poll = 0; ; ++poll) {
        if (clock_gettime(4, now)) return 15;
        if (poll >= 2000 || now[0] > start[0] + 2 ||
            (now[0] == start[0] + 2 && now[1] >= start[1])) return 5;
        if (*done == 1) break;
        if (status) return 14;
        if (sceKernelUsleep(1000)) return 5;
    }
    __asm__ volatile("mfence" ::: "memory");
    if (status) return 14;
    if (out[-1] != guard || out[words] != guard || out[words - 1] != answer) return 6;
    if (marker && out[words - 2] != marker) return 6;
    for (unsigned i = 0; i + 1 < words; ++i) if (out[i] == guard) return 7;
    *busy = 0;
    return 0;
}

typedef int (*measurement)(int, int, uint32_t *, int *);

static int measure(int fd, int results, measurement run)
{
    int64_t phys;
    void *addr = NULL;
    int busy = 0, rc = 9;
    int64_t end = sceKernelGetDirectMemorySize();
    if (end < 65536 || sceKernelAllocateDirectMemory(0, end, 65536, 65536, ORBIS_KERNEL_WC_GARLIC, &phys)) return 9;
    if (!sceKernelMapDirectMemory(&addr, 65536, ORBIS_KERNEL_PROT_CPU_RW | ORBIS_KERNEL_PROT_GPU_RW, 0, phys, 65536)) {
        if (addr && !((uintptr_t)addr & 65535) && ((uintptr_t)addr >> 40) == 0)
            rc = run(fd, results, addr, &busy);
        if (busy) return rc;
        if (sceKernelMunmap(addr, 65536)) return 10;
    }
    if (sceKernelReleaseDirectMemory(phys, 65536)) return 11;
    return rc;
}
