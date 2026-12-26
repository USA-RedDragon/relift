typedef unsigned int SceUInt;
typedef int SceUID;

extern SceUID sceKernelCreateThread(const char *name, int (*entry)(SceUInt, void *), int prio, int stack, SceUInt attr,
                                    int affinity, const void *opt);
extern int sceKernelStartThread(SceUID thid, SceUInt len, const void *argp);
extern int sceKernelExitDeleteThread(int status);
extern int sceKernelDelayThread(SceUInt us);
extern int sceKernelWaitThreadEnd(SceUID thid, int *stat, SceUInt *timeout);
extern SceUID sceKernelGetThreadId(void);
extern SceUID sceKernelCreateSema(const char *name, SceUInt attr, int init, int max, const void *opt);
extern int sceKernelSignalSema(SceUID id, int n);
extern int sceKernelWaitSema(SceUID id, int n, SceUInt *timeout);
extern SceUID sceKernelCreateMutex(const char *name, SceUInt attr, int init, const void *opt);
extern int sceKernelLockMutex(SceUID id, int n, SceUInt *timeout);
extern int sceKernelUnlockMutex(SceUID id, int n);
extern SceUID sceKernelCreateEventFlag(const char *name, SceUInt attr, SceUInt bits, const void *opt);
extern int sceKernelSetEventFlag(SceUID id, SceUInt bits);
extern int sceKernelWaitEventFlag(SceUID id, SceUInt bits, SceUInt mode, SceUInt *out, SceUInt *timeout);
extern int sceKernelCreateLwMutex(void *work, const char *name, SceUInt attr, int init, const void *opt);
extern int sceKernelLockLwMutex(void *work, int n, SceUInt *timeout);
extern int sceKernelUnlockLwMutex(void *work, int n);
extern SceUID sceKernelAllocMemBlock(const char *name, SceUInt type, int size, const void *opt);
extern int sceKernelGetMemBlockBase(SceUID id, void **base);
extern int sceKernelFreeMemBlock(SceUID id);
extern int sceKernelExitProcess(int status);
extern int sceClibPrintf(const char *fmt, ...);

#define ROUNDS 2
#define WORKERS 3

static SceUID sema;
static SceUID mutex;
static SceUID flags;
static long long lw[4];
static int *counter;
static int order[ROUNDS * WORKERS];
static int turns;

static int worker(SceUInt len, void *argp)
{
    int me = *(int *)argp;
    for (int r = 0; r < ROUNDS; r++) {
        SceUInt seen = 0;
        sceKernelWaitEventFlag(flags, 1u << me, 4, &seen, 0);
        sceKernelLockMutex(mutex, 1, 0);
        sceKernelLockLwMutex(lw, 1, 0);
        *counter = *counter * 10 + me + 1;
        order[turns++] = me;
        sceKernelUnlockLwMutex(lw, 1);
        sceKernelUnlockMutex(mutex, 1);
        sceClibPrintf("worker %d round %d: counter %d (len %u)\n", me, r, *counter, len);
        sceKernelSetEventFlag(flags, 1u << ((me + 1) % WORKERS));
    }
    sceKernelSignalSema(sema, 1);
    return 100 + me;
}

int module_start(SceUInt args, void *argp)
{
    (void)args;
    (void)argp;
    SceUID block = sceKernelAllocMemBlock("counter", 0x0C20D060u, 0x1000, 0);
    void *base = 0;
    if (block < 0 || sceKernelGetMemBlockBase(block, &base) != 0) {
        sceClibPrintf("memblock failed: 0x%08x\n", block);
        return sceKernelExitProcess(1);
    }
    counter = base;
    sema = sceKernelCreateSema("done", 0, 0, WORKERS, 0);
    mutex = sceKernelCreateMutex("count", 0, 0, 0);
    flags = sceKernelCreateEventFlag("turn", 0x1000, 0, 0);
    sceKernelCreateLwMutex(lw, "lw", 0, 0, 0);
    int bad = sceKernelSignalSema(sema, WORKERS + 1);
    sceClibPrintf("main %s: sema overflow 0x%08x\n", sceKernelGetThreadId() > 0 ? "runs" : "lost", bad);
    SceUID th[WORKERS];
    for (int i = 0; i < WORKERS; i++) {
        th[i] = sceKernelCreateThread("worker", worker, 0x10000100, 0x4000, 0, 0, 0);
        sceKernelStartThread(th[i], sizeof i, &i);
    }
    sceKernelDelayThread(1000);
    sceKernelSetEventFlag(flags, 1);
    sceKernelWaitSema(sema, WORKERS, 0);
    int sum = 0;
    for (int i = 0; i < WORKERS; i++) {
        int stat = 0;
        sceKernelWaitThreadEnd(th[i], &stat, 0);
        sum += stat;
    }
    sceClibPrintf("order");
    for (int i = 0; i < turns; i++)
        sceClibPrintf(" %d", order[i]);
    sceClibPrintf("\ncounter %d, exit sum %d, free 0x%08x\n", *counter, sum, sceKernelFreeMemBlock(block));
    return sceKernelExitProcess(0);
}
