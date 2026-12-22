#include <errno.h>
#include <fcntl.h>
#include <orbis/Pad.h>
#include <orbis/UserService.h>
#include <orbis/VideoOut.h>
#include <orbis/libkernel.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#include "names.h"

extern void __init_libc(char **envp, const char *progname);

static FILE *out;
static int failures;

static void check(const char *name, int ok, const char *fmt, ...)
{
    char d[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(d, sizeof d, fmt, ap);
    va_end(ap);
    failures += !ok;
    fprintf(out, "check %s %s %s\n", name, ok ? "PASS" : "FAIL", d);
    fflush(out);
}

static void hex(const char *what, const void *p, size_t n)
{
    fprintf(out, "hex %s", what);
    for (size_t i = 0; i < n; i++)
        fprintf(out, "%s%02x", i % 16 ? " " : "\nhex  ", ((const uint8_t *)p)[i]);
    fprintf(out, "\n");
    fflush(out);
}

static int ctor_runs;
__attribute__((constructor)) static void count_ctor(void) { ++ctor_runs; }

static _Thread_local int tls_a = 7;
static _Thread_local char tls_b[100] = {1, 2, 3};
static _Thread_local int tls_z;

static void test_ctor_tls(void)
{
    check("init_array_once", ctor_runs == 1, "constructor ran %d time(s) before relift_test_main", ctor_runs);
    errno = 0;
    int fd = open("/data/relift-spike/does-not-exist", 0);
    check("errno", fd < 0 && errno == ENOENT, "fd=%d errno=%d (ENOENT=%d)", fd, errno, ENOENT);
}

static void *tls_thread(void *arg)
{
    int *r = arg;
    r[0] = tls_a;
    r[1] = tls_b[2];
    r[2] = tls_z;
    r[3] = (int)(((uintptr_t)&tls_z & 3) == 0);
    tls_a = 99;
    tls_z = 77;
    return NULL;
}

static void test_threads(void)
{
    int r[2][4] = {{-1, -1, -1, -1}, {-1, -1, -1, -1}};
    for (int i = 0; i < 2; i++) {
        pthread_t t;
        int c = pthread_create(&t, NULL, tls_thread, r[i]);
        int j = c == 0 ? pthread_join(t, NULL) : -1;
        check(i ? "tls_second_thread" : "tls_first_thread",
              c == 0 && j == 0 && r[i][0] == 7 && r[i][1] == 3 && r[i][2] == 0 && r[i][3] == 1,
              "create=%d join=%d saw a=%d b2=%d z=%d aligned=%d (want 7 3 0 1; the other thread wrote 99 and 77)", c, j,
              r[i][0], r[i][1], r[i][2], r[i][3]);
    }
}

static void test_mmap(void)
{
    size_t sizes[] = {16384, 100000, 1 << 20, 3 << 20};
    int bad = 0;
    char d[200] = "";
    for (unsigned i = 0; i < 4; i++) {
        void *p = mmap(NULL, sizes[i], PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (p == MAP_FAILED) {
            bad++;
            snprintf(d + strlen(d), sizeof d - strlen(d), " [%zu failed errno %d]", sizes[i], errno);
            continue;
        }
        memset(p, 0xa5, sizes[i]);
        if ((uintptr_t)p & 16383)
            bad++;
        snprintf(d + strlen(d), sizeof d - strlen(d), " %p", p);
        munmap(p, sizes[i]);
    }
    check("mmap_alignment", !bad, "addresses:%s", d);
    void *m = malloc(10u << 20), *r = m ? realloc(m, 20u << 20) : NULL;
    check("malloc_realloc", m && r && ((uintptr_t)r & 15) == 0, "10MiB->20MiB %p", r);
    free(r ? r : m);
}

static void test_stat(const char *dir)
{
    char path[256];
    snprintf(path, sizeof path, "%s/stat-probe.bin", dir);
    FILE *f = fopen(path, "wb");
    static char blob[12345];
    int wrote = f && fwrite(blob, 1, sizeof blob, f) == sizeof blob;
    if (f)
        fclose(f);
    struct stat st;
    memset(&st, 0xee, sizeof st);
    int r = stat(path, &st);
    time_t now = time(NULL);
    fprintf(out, "stat sizeof=%zu mode=%o size=%lld nlink=%u mtime=%lld now=%lld blksize=%d\n", sizeof st,
            (unsigned)st.st_mode, (long long)st.st_size, (unsigned)st.st_nlink, (long long)st.st_mtime,
            (long long)now, (int)st.st_blksize);
    hex("struct stat", &st, sizeof st);
    check("stat_layout",
          wrote && r == 0 && S_ISREG(st.st_mode) && st.st_size == 12345 && st.st_blksize > 0 &&
              llabs((long long)st.st_mtime - (long long)now) < 3600,
          "r=%d size=%lld mode=%o", r, (long long)st.st_size, (unsigned)st.st_mode);
    int fd = open(path, 0);
    struct stat s2;
    memset(&s2, 0xee, sizeof s2);
    int r2 = fd >= 0 ? fstat(fd, &s2) : -1;
    if (fd >= 0)
        close(fd);
    hex("struct stat via fstat", &s2, sizeof s2);
    check("fstat_layout", r2 == 0 && s2.st_size == 12345 && S_ISREG(s2.st_mode) && s2.st_mtime == st.st_mtime,
          "r=%d size=%lld mode=%o mtime=%lld errno=%d", r2, (long long)s2.st_size, (unsigned)s2.st_mode,
          (long long)s2.st_mtime, errno);
    struct stat sd;
    int r3 = stat(dir, &sd);
    check("stat_dir", r3 == 0 && S_ISDIR(sd.st_mode), "r=%d mode=%o", r3, (unsigned)sd.st_mode);
    unlink(path);
    check("unlink", stat(path, &st) != 0, "after unlink stat errno=%d", errno);
}

static void test_names(void)
{
    OrbisKernelModule mods[128];
    size_t n = 0;
    int r = sceKernelGetModuleList(mods, 128, &n);
    int missing = 0;
    char d[400] = "";
    for (unsigned i = 0; i < sizeof names / sizeof *names; i++) {
        void *p = NULL;
        int found = 0;
        for (size_t m = 0; m < n && m < 128 && !found; m++)
            found = sceKernelDlsym(mods[m], names[i], &p) == 0 && p;
        if (!found) {
            missing++;
            if (strlen(d) < 300)
                snprintf(d + strlen(d), sizeof d - strlen(d), " %s", names[i]);
        }
    }
    check("libkernel_names", r == 0 && !missing, "modules=%zu names=%zu missing:%s", n, sizeof names / sizeof *names, d);
}

static void test_pad(void)
{
    int32_t user = -1;
    sceUserServiceInitialize(NULL);
    int r2 = sceUserServiceGetInitialUser(&user);
    scePadInit();
    int h = scePadOpen(user, 0, 0, NULL);
    int own = h >= 0;
    if (!own)
        h = scePadGetHandle(user, 0, 0);
    OrbisPadData d;
    memset(&d, 0xcc, sizeof d);
    int rr = -1;
    for (int i = 0; i < 20 && rr < 0; i++) {
        rr = scePadReadState(h, &d);
        sceKernelUsleep(20000);
    }
    hex("pad record (first 0x70)", &d, 0x70);
    int sticks = d.leftStick.x > 0x40 && d.leftStick.x < 0xc0 && d.leftStick.y > 0x40 && d.leftStick.y < 0xc0 &&
                 d.rightStick.x > 0x40 && d.rightStick.x < 0xc0 && d.rightStick.y > 0x40 && d.rightStick.y < 0xc0;
    check("pad_layout", r2 >= 0 && h >= 0 && rr >= 0 && d.connected == 1 && sticks,
          "user=%d handle=%d (own=%d) read=%d connected=%d buttons=%08x ls=%02x,%02x rs=%02x,%02x l2=%u r2=%u ts=%llu",
          user, h, own, rr, d.connected, d.buttons, d.leftStick.x, d.leftStick.y, d.rightStick.x, d.rightStick.y,
          d.analogButtons.l2, d.analogButtons.r2, (unsigned long long)d.timestamp);
    if (own)
        scePadClose(h);
}

enum { W = 1280, H = 720, FRAME = W * H * 4 };

static void paint(uint32_t *p, int which)
{
    static const uint32_t bars[] = {0xff0000ff, 0xff00ff00, 0xffff0000, 0xffffffff, 0xff00ffff, 0xffff00ff};
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            p[y * W + x] = which ? bars[(x * 6 / W + 3) % 6] : bars[x * 6 / W];
}

static void test_video(void)
{
    int v = sceVideoOutOpen(ORBIS_VIDEO_USER_MAIN, ORBIS_VIDEO_OUT_BUS_MAIN, 0, NULL);
    int64_t dm = 0;
    void *addr = NULL;
    int a = sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), 2 * FRAME, 16384, 3, &dm);
    int m = a < 0 ? -1 : sceKernelMapDirectMemory(&addr, 2 * FRAME, 0x33, 0, dm, 16384);
    int ok = v >= 0 && a >= 0 && m >= 0;
    OrbisVideoOutFlipStatus st;
    memset(&st, 0xcc, sizeof st);
    int reg = -1, sub = -1, gs = -1;
    uint64_t count0 = 0;
    if (ok) {
        void *bufs[2] = {addr, (uint8_t *)addr + FRAME};
        paint(bufs[0], 0);
        paint(bufs[1], 1);
        OrbisVideoOutBufferAttribute at;
        memset(&at, 0xcc, sizeof at);
        sceVideoOutSetBufferAttribute(&at, ORBIS_VIDEO_OUT_PIXEL_FORMAT_A8B8G8R8_SRGB,
                                      ORBIS_VIDEO_OUT_TILING_MODE_LINEAR, 0, W, H, W);
        hex("buffer attribute", &at, sizeof at);
        reg = sceVideoOutRegisterBuffers(v, 0, bufs, 2, &at);
        gs = sceVideoOutGetFlipStatus(v, &st);
        count0 = st.count;
        for (int i = 0; i < 6; i++) {
            sub = sceVideoOutSubmitFlip(v, i & 1, ORBIS_VIDEO_OUT_FLIP_VSYNC, 100 + i);
            for (int t = 0; t < 100; t++) {
                gs = sceVideoOutGetFlipStatus(v, &st);
                if (gs == 0 && !st.numFlipPending && st.currentBuffer == (i & 1))
                    break;
                sceKernelUsleep(5000);
            }
            sceKernelUsleep(400000);
        }
        gs = sceVideoOutGetFlipStatus(v, &st);
    }
    hex("flip status", &st, sizeof st);
    check("video_flip_layout",
          ok && reg >= 0 && sub >= 0 && gs == 0 && st.count >= count0 + 6 && st.numFlipPending == 0 &&
              st.currentBuffer == 1 && st.flipArg == 105,
          "open=%d alloc=%d map=%d reg=%d submit=%d status=%d count %llu->%llu pending=%d cur=%d arg=%lld", v, a, m,
          reg, sub, gs, (unsigned long long)count0, (unsigned long long)st.count, st.numFlipPending, st.currentBuffer,
          (long long)st.flipArg);
    if (v >= 0)
        sceVideoOutClose(v);
    if (m >= 0)
        sceKernelMunmap(addr, 2 * FRAME);
    if (a >= 0)
        sceKernelReleaseDirectMemory(dm, 2 * FRAME);
}

static volatile uintptr_t seen_rip, seen_rsp, seen_rbp, seen_rbx;
static volatile int seen_sig;
static unsigned char uc_dump[256];

static void on_sig(int sig, siginfo_t *si, void *vuc)
{
    const unsigned char *uc = vuc;
    (void)si;
    seen_sig = sig;
    seen_rip = *(const uintptr_t *)(uc + 0xe0);
    seen_rsp = *(const uintptr_t *)(uc + 0xf8);
    seen_rbp = *(const uintptr_t *)(uc + 0x88);
    seen_rbx = *(const uintptr_t *)(uc + 0x80);
    memcpy(uc_dump, uc, sizeof uc_dump);
}


static void test_crash(void)
{
    struct sigaction sa, old;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_sig;
    sa.sa_flags = SA_SIGINFO;
    int r = sigaction(SIGUSR1, &sa, &old);
    uintptr_t sp_before, bp_before;
    __asm__ volatile("movq %%rsp, %0\n\tmovq %%rbp, %1" : "=r"(sp_before), "=r"(bp_before));
    long rc;
    __asm__ volatile("movabsq $0x1122334455667788, %%rbx\n\t"
                     "movl $30, %%edi\n\t"
                     "callq raise\n\t"
                     : "=a"(rc)
                     :
                     : "rbx", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "memory", "cc");
    sigaction(SIGUSR1, &old, NULL);
    hex("ucontext in handler (first 256)", uc_dump, 256);
    check("crash_registers",
          r == 0 && seen_sig == 30 && seen_rbx == 0x1122334455667788ull && seen_rbp >= seen_rsp && seen_rbp - seen_rsp < 65536 &&
              seen_rsp < sp_before && sp_before - seen_rsp < 8192 && seen_rip > 0x1000,
          "rbx=%llx (want 1122334455667788) rbp=%p (inside raise's frame, caller's was %p) rsp=%p (below %p) rip=%p", (unsigned long long)seen_rbx,
          (void *)seen_rbp, (void *)bp_before, (void *)seen_rsp, (void *)sp_before, (void *)seen_rip);
}

__attribute__((visibility("default"))) int relift_test_main(const char *outdir)
{
    static char *envp[] = {NULL, NULL, NULL};
    __init_libc(envp, "relift-console-test");
    char path[256];
    snprintf(path, sizeof path, "%s/console-test.log", outdir);
    out = fopen(path, "w");
    if (!out)
        return 90;
    fprintf(out, "relift console test: sdk libc, ctor marker %d\n", ctor_runs);
    test_ctor_tls();
    test_threads();
    test_mmap();
    test_stat(outdir);
    test_names();
    test_pad();
    test_video();
    test_crash();
    fprintf(out, "result failures=%d\n", failures);
    fclose(out);
    return failures;
}
