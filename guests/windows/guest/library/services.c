/* An owned no-CRT DLL that leans on the host services relift provides:
 * the CRT heap, string and init/exit helpers, kernel32 locks, one-time init,
 * last-error and errno slots, module lookup and clocks. */
typedef unsigned long long word;
__declspec(dllimport) void * io_BufCtor(void *) __asm__("??0?$basic_streambuf@DU?$char_traits@D@std@@@std@@IEAA@XZ");
__declspec(dllimport) void io_BufDtor(void *) __asm__("??1?$basic_streambuf@DU?$char_traits@D@std@@@std@@UEAA@XZ");
__declspec(dllimport) word io_Sputn(void *, const char *, word) __asm__("?sputn@?$basic_streambuf@DU?$char_traits@D@std@@@std@@QEAA_JPEBD_J@Z");
__declspec(dllimport) char * io_Pninc(void *) __asm__("?_Pninc@?$basic_streambuf@DU?$char_traits@D@std@@@std@@IEAAPEADXZ");
__declspec(dllimport) void io_IosDtor(void *) __asm__("??1?$basic_ios@DU?$char_traits@D@std@@@std@@UEAA@XZ");
__declspec(dllimport) void io_Setstate(void *, unsigned, int) __asm__("?setstate@?$basic_ios@DU?$char_traits@D@std@@@std@@QEAAXH_N@Z");
__declspec(dllimport) void * io_IosCtor(void *) __asm__("??0?$basic_ios@DU?$char_traits@D@std@@@std@@IEAA@XZ");
__declspec(dllimport) void io_Osfx(void *) __asm__("?_Osfx@?$basic_ostream@DU?$char_traits@D@std@@@std@@QEAAXXZ");
__declspec(dllimport) void * io_Manip(void *, void *) __asm__("??6?$basic_ostream@DU?$char_traits@D@std@@@std@@QEAAAEAV01@P6AAEAVios_base@1@AEAV21@@Z@Z");
__declspec(dllimport) void * io_Float(void *, float) __asm__("??6?$basic_ostream@DU?$char_traits@D@std@@@std@@QEAAAEAV01@M@Z");
__declspec(dllimport) void * io_StreamCtor(void *, void *, int) __asm__("??0?$basic_iostream@DU?$char_traits@D@std@@@std@@QEAA@PEAV?$basic_streambuf@DU?$char_traits@D@std@@@1@@Z");
__declspec(dllimport) void io_StreamDtor(void *) __asm__("??1?$basic_iostream@DU?$char_traits@D@std@@@std@@UEAA@XZ");
__declspec(dllimport) void * io_Precision(void *, word) __asm__("?setprecision@std@@YA?AU?$_Smanip@_J@1@_J@Z");
__declspec(dllimport) void io_BufLock(void *) __asm__("?_Lock@?$basic_streambuf@DU?$char_traits@D@std@@@std@@UEAAXXZ");
__declspec(dllimport) void io_BufUnlock(void *) __asm__("?_Unlock@?$basic_streambuf@DU?$char_traits@D@std@@@std@@UEAAXXZ");
__declspec(dllimport) int io_Uncaught(void) __asm__("?uncaught_exception@std@@YA_NXZ");
static word fixed(word *ios) {
    ios[3] = (ios[3] & ~0x3000ull) | 0x2000;
    return (word)ios;
}
static char storage[20];
static unsigned overflow(word *b, unsigned ch) {
    b[2] = b[6] = (word)storage;
    *((unsigned *)(b + 9) + 1) = sizeof storage;
    *io_Pninc(b) = (char)ch;
    return ch;
}
__declspec(dllexport) word streams(void) {
    static const unsigned ivb[] = {0, 152}, ovb[] = {0, 136};
    word obj[31] = {(word)ivb, 0, (word)ovb}, *ios = obj + 19, *buf = obj + 3;
    word vt[] = {0, (word)io_BufLock, (word)io_BufUnlock, (word)overflow};
    word manip[2] = {0};
    if (io_IosCtor(ios) != ios || io_StreamCtor(obj, buf, 0) != obj || io_BufCtor(buf) != buf) return 1;
    if (ios[9] != (word)buf || ios[4] != 6 || ios[5] || *(char *)(ios + 11) != ' ') return 2;
    buf[0] = (word)vt;
    if (io_Precision(manip, 3) != manip || !manip[0]) return 3;
    ((void (*)(void *, word))manip[0])(ios, manip[1]);
    if (ios[4] != 3 || io_Manip(obj + 2, fixed) != obj + 2 || io_Float(obj + 2, 1.25f) != obj + 2) return 4;
    io_BufLock(buf);
    if (io_Sputn(buf, "f", 1) != 1 || io_Uncaught()) return 5;
    io_Setstate(ios, 0, 0);
    io_Osfx(obj + 2);
    io_BufUnlock(buf);
    if (buf[6] != (word)(storage + 6) || *((unsigned *)(buf + 9) + 1) != 14) return 6;
    for (int i = 0; i < 6; ++i) if (storage[i] != "1.250f"[i]) return 7;
    io_BufDtor(buf);
    io_StreamDtor(obj + 4);
    io_IosDtor(ios);
    return 100;
}

__declspec(dllimport) void * ppl_TaskContext(void *) __asm__("??0task_continuation_context@Concurrency@@AEAA@XZ");
__declspec(dllimport) unsigned ppl_GetCurrentThreadId(void) __asm__("?GetCurrentThreadId@platform@details@Concurrency@@YAJXZ");
__declspec(dllimport) void ppl_CallInContext(void *, void *, int) __asm__("?_CallInContext@_ContextCallback@details@Concurrency@@QEBAXV?$function@$$A6AXXZ@std@@_N@Z");
__declspec(dllimport) void ppl_Capture(void *) __asm__("?_Capture@_ContextCallback@details@Concurrency@@AEAAXXZ");
__declspec(dllimport) void ppl_LogCancelTask(void *) __asm__("?_LogCancelTask@_TaskEventLogger@details@Concurrency@@QEAAXXZ");
__declspec(dllimport) void ppl_LogScheduleTask(void *, int) __asm__("?_LogScheduleTask@_TaskEventLogger@details@Concurrency@@QEAAX_N@Z");
__declspec(dllimport) void ppl_LogTaskCompleted(void *) __asm__("?_LogTaskCompleted@_TaskEventLogger@details@Concurrency@@QEAAXXZ");
__declspec(dllimport) void ppl_LogTaskExecutionCompleted(void *) __asm__("?_LogTaskExecutionCompleted@_TaskEventLogger@details@Concurrency@@QEAAXXZ");
__declspec(dllimport) void ppl_LogWorkItemCompleted(void *) __asm__("?_LogWorkItemCompleted@_TaskEventLogger@details@Concurrency@@QEAAXXZ");
__declspec(dllimport) void ppl_LogWorkItemStarted(void *) __asm__("?_LogWorkItemStarted@_TaskEventLogger@details@Concurrency@@QEAAXXZ");
__declspec(dllimport) void ppl_Release_chore(void *) __asm__("?_Release_chore@details@Concurrency@@YAXPEAU_Threadpool_chore@12@@Z");
__declspec(dllimport) void ppl_Reset(void *) __asm__("?_Reset@_ContextCallback@details@Concurrency@@AEAAXXZ");
__declspec(dllimport) int ppl_Schedule_chore(void *) __asm__("?_Schedule_chore@details@Concurrency@@YAHPEAU_Threadpool_chore@12@@Z");
static void work(word *p) { *p += 7; }
static void drop(word *p, word release) { p[1] += release ? 9 : 5; }
static void run(word *p) { p[1] += 2; }
__declspec(dllexport) word tasks(void) {
    word ctx[3] = {7, 8, 9}, total = 1, chore[] = {0, (word)work, (word)&total};
    word vt[5] = {0, 0, (word)run, 0, (word)drop}, obj[] = {(word)vt, 0}, fn[8] = {0};
    if (ppl_TaskContext(ctx) != ctx || ctx[0] || ctx[1] || ctx[2] != 9) return 1;
    ppl_Capture(ctx);
    if (!ppl_GetCurrentThreadId() || ppl_GetCurrentThreadId() != ppl_GetCurrentThreadId()) return 2;
    ppl_LogScheduleTask(ctx, 1);
    ppl_LogWorkItemStarted(ctx);
    if (ppl_Schedule_chore(chore) || !chore[0] || total != 8) return 3;
    ppl_Release_chore(chore);
    if (chore[0]) return 4;
    ppl_LogWorkItemCompleted(ctx);
    fn[7] = (word)obj;
    ppl_CallInContext(ctx, fn, 0);
    if (obj[1] != 11) return 5;
    ppl_LogTaskExecutionCompleted(ctx);
    ppl_LogTaskCompleted(ctx);
    ppl_LogCancelTask(ctx);
    ppl_Reset(ctx);
    return 100;
}
__declspec(dllimport) void _Cnd_init_in_situ(void *);
__declspec(dllimport) void _Cnd_destroy_in_situ(void *);
__declspec(dllimport) int _Cnd_broadcast(void *);
__declspec(dllimport) int _Mtx_current_owns(void *);
__declspec(dllexport) word condition(word live) {
    word cv[10] = {0, 1, 0, 0, 0, 0, 0, 0, 0, 42};
    _Cnd_init_in_situ(cv);
    if (cv[1] || cv[9] != 42 || _Cnd_broadcast(cv)) return 0;
    cv[1] = live;
    _Cnd_destroy_in_situ(cv);
    return 1;
}
__declspec(dllimport) void epCreate(void *) __asm__("?__ExceptionPtrCreate@@YAXPEAX@Z");
__declspec(dllimport) void epDestroy(void *) __asm__("?__ExceptionPtrDestroy@@YAXPEAX@Z");
__declspec(dllimport) void epCopy(void *, const void *) __asm__("?__ExceptionPtrCopy@@YAXPEAXPEBX@Z");
__declspec(dllimport) void epAssign(void *, const void *) __asm__("?__ExceptionPtrAssign@@YAXPEAXPEBX@Z");
__declspec(dllimport) unsigned char epToBool(void *) __asm__("?__ExceptionPtrToBool@@YA_NPEBX@Z");
__declspec(dllexport) word exception_state(word live) {
    word a[2] = {1, 2}, b[2] = {3, 4};
    epCreate(a);
    if (a[0] || a[1] || epToBool(a)) return 0;
    epCopy(b, a);
    if (b[0] || b[1] || epToBool(b)) return 0;
    if (live) {
        a[0] = 1;
        if (!epToBool(a)) return 0;
    }
    epAssign(b, a);
    epDestroy(a);
    epDestroy(b);
    return 1;
}
typedef void (*pv)(void);
typedef int (*pi)(void);
__declspec(dllimport) void *malloc(word);
__declspec(dllimport) void *calloc(word, word);
__declspec(dllimport) void *realloc(void *, word);
__declspec(dllimport) void free(void *);
__declspec(dllimport) void *memcpy(void *, const void *, word);
__declspec(dllimport) void *memmove(void *, const void *, word);
__declspec(dllimport) void *memset(void *, int, word);
__declspec(dllimport) int memcmp(const void *, const void *, word);
__declspec(dllimport) const void *memchr(const void *, int, word);
__declspec(dllimport) const char *strchr(const char *, int);
__declspec(dllimport) int strncmp(const char *, const char *, word);
__declspec(dllimport) word strlen(const char *);
__declspec(dllimport) int *_errno(void);
__declspec(dllimport) void _initterm(pv *, pv *);
__declspec(dllimport) int _initterm_e(pi *, pi *);
__declspec(dllimport) int _initialize_onexit_table(void *);
__declspec(dllimport) int _register_onexit_function(void *, pi);
__declspec(dllimport) int _execute_onexit_table(void *);
__declspec(dllimport) void *HeapCreate(unsigned, word, word);
__declspec(dllimport) int HeapDestroy(void *);
__declspec(dllimport) word HeapSize(void *, unsigned, void *);
__declspec(dllimport) void *HeapReAlloc(void *, unsigned, void *, word);
__declspec(dllimport) void *EncodePointer(void *);
__declspec(dllimport) void *DecodePointer(void *);
__declspec(dllimport) void *InterlockedFlushSList(void *);
__declspec(dllimport) void *LoadLibraryW(const unsigned short *);
__declspec(dllimport) int FreeLibrary(void *);
__declspec(dllimport) unsigned *RtlLookupFunctionEntry(word, word *, void *);
__declspec(dllimport) void *RtlPcToFileHeader(void *, void **);
__declspec(dllimport) void *GetProcessHeap(void);
__declspec(dllimport) void *HeapAlloc(void *, unsigned, word);
__declspec(dllimport) int HeapFree(void *, unsigned, void *);
__declspec(dllimport) unsigned GetLastError(void);
__declspec(dllimport) void SetLastError(unsigned);
__declspec(dllimport) unsigned GetCurrentThreadId(void);
__declspec(dllimport) int InitializeCriticalSectionAndSpinCount(void *, unsigned);
__declspec(dllimport) int InitializeCriticalSectionEx(void *, unsigned, unsigned);
__declspec(dllimport) void InitializeSRWLock(void *);
__declspec(dllimport) void InitializeConditionVariable(void *);
__declspec(dllimport) void EnterCriticalSection(void *);
__declspec(dllimport) void LeaveCriticalSection(void *);
__declspec(dllimport) void DeleteCriticalSection(void *);
__declspec(dllimport) void AcquireSRWLockExclusive(void *);
__declspec(dllimport) void ReleaseSRWLockExclusive(void *);
__declspec(dllimport) void AcquireSRWLockShared(void *);
__declspec(dllimport) void ReleaseSRWLockShared(void *);
__declspec(dllimport) unsigned char TryAcquireSRWLockExclusive(void *);
__declspec(dllimport) int InitOnceBeginInitialize(void *, unsigned, int *, void **);
__declspec(dllimport) int InitOnceComplete(void *, unsigned, void *);
__declspec(dllimport) int QueryPerformanceCounter(long long *);
__declspec(dllimport) int QueryPerformanceFrequency(long long *);
__declspec(dllimport) void *GetModuleHandleW(const unsigned short *);
__declspec(dllimport) void *GetProcAddress(void *, const char *);
__declspec(dllimport) void *GetModuleHandleA(const char *);
__declspec(dllimport) int GetModuleHandleExA(unsigned, const char *, void **);
__declspec(dllimport) int GetModuleHandleExW(unsigned, const unsigned short *, void **);
__declspec(dllimport) unsigned GetModuleFileNameA(void *, char *, unsigned);
__declspec(dllimport) unsigned GetModuleFileNameW(void *, unsigned short *, unsigned);
__declspec(dllimport) int SleepConditionVariableCS(void *, void *, unsigned);
__declspec(dllimport) int IsProcessorFeaturePresent(unsigned);
__declspec(dllimport) int DisableThreadLibraryCalls(void *);
__declspec(dllimport) float ceilf(float);
__declspec(dllimport) void abort(void);
__declspec(dllimport) word lock_peer(word);
__declspec(dllimport) void _Mtx_init_in_situ(void *, int);
__declspec(dllimport) int _Mtx_lock(void *);
__declspec(dllimport) int _Mtx_unlock(void *);
__declspec(dllimport) void _Mtx_destroy_in_situ(void *);
__declspec(dllimport) int getenv_s(word *, char *, word, const char *);
__declspec(dllimport) int wcscpy_s(unsigned short *, word, const unsigned short *);
__declspec(dllimport) void __std_type_info_destroy_list(void *);
__declspec(dllimport) int _splitpath_s(const char *, char *, word, char *, word, char *, word, char *, word);
__declspec(dllimport) int _stricmp(const char *, const char *);
__declspec(dllimport) int strcpy_s(char *, word, const char *);
__declspec(dllimport) int strcat_s(char *, word, const char *);
__declspec(dllimport) const unsigned short *wcschr(const unsigned short *, unsigned short);
__declspec(dllimport) const unsigned short *wcsrchr(const unsigned short *, unsigned short);
__declspec(dllimport) const unsigned short *wcsstr(const unsigned short *, const unsigned short *);
__declspec(dllimport) int atoi(const char *);
__declspec(dllimport) long wcstol(const unsigned short *, unsigned short **, int);
__declspec(dllimport) int _dupenv_s(char **, word *, const char *);
__declspec(dllimport) int _wgetenv_s(word *, unsigned short *, word, const unsigned short *);
__declspec(dllimport) int _waccess(const unsigned short *, int);
__declspec(dllimport) long RegOpenKeyExA(void *, const char *, unsigned, unsigned, void **);
__declspec(dllimport) long RegOpenKeyExW(void *, const unsigned short *, unsigned, unsigned, void **);
__declspec(dllimport) long RegCloseKey(void *);
__declspec(dllimport) float sinf(float);
__declspec(dllimport) float cosf(float);
__declspec(dllimport) float powf(float, float);
__declspec(dllimport) float exp2f(float);
__declspec(dllimport) float log2f(float);
__declspec(dllimport) double log2(double);
__declspec(dllimport) double floor(double);
__declspec(dllimport) float floorf(float);
__declspec(dllimport) float roundf(float);
__declspec(dllimport) float atanf(float);
__declspec(dllimport) float tanf(float);
__declspec(dllimport) unsigned long long GetTickCount64(void);
__declspec(dllimport) void WakeAllConditionVariable(void *);
__declspec(dllimport) void WakeConditionVariable(void *);
__declspec(dllimport) int MultiByteToWideChar(unsigned, unsigned, const char *, int, unsigned short *, int);
__declspec(dllimport) int WideCharToMultiByte(unsigned, unsigned, const unsigned short *, int, char *, int, const char *, int *);

static word inits, exits;
static void ctor_a(void) { inits = inits * 10 + 1; }
static void ctor_b(void) { inits = inits * 10 + 2; }
static int ctor_e(void) { inits = inits * 10 + 3; return 0; }
static int bye_a(void) { exits = exits * 10 + 1; return 0; }
static int bye_b(void) { exits = exits * 10 + 2; return 0; }
static pv ctors[] = {0, ctor_a, 0, ctor_b};
static pi ectors[] = {ctor_e, 0};
static void *table[3];
static char cs[40];
static void *srw;
static void *once;
static word shared;

__declspec(dllimport) char *GetCommandLineA(void);
__declspec(dllimport) unsigned short *GetCommandLineW(void);
__declspec(dllimport) void GetStartupInfoW(void *);
__declspec(dllimport) void *GetStdHandle(unsigned);
__declspec(dllimport) int GetCPInfo(unsigned, void *);
__declspec(dllimport) int IsValidCodePage(unsigned);
__declspec(dllimport) unsigned short *GetEnvironmentStringsW(void);
__declspec(dllimport) int FreeEnvironmentStringsW(unsigned short *);
__declspec(dllimport) unsigned GetACP(void);
__declspec(dllimport) unsigned GetOEMCP(void);
__declspec(dllimport) void *CreateThread(void *, word, unsigned (*)(void *), void *, unsigned, unsigned *);
static unsigned thread_id, creator, worker_seen;
static unsigned init_worker(void *arg)
{
    if (arg == &worker_seen && GetCurrentThreadId() == thread_id && thread_id != creator)
        worker_seen = 1;
    return 138;
}
int start(void *module, unsigned reason, void *reserved)
{
    if (reason == 1) {
        unsigned short *a = GetEnvironmentStringsW(), *b = GetEnvironmentStringsW();
        if (!a || !b || a == b || a[0] || a[1] || !FreeEnvironmentStringsW(a) || !FreeEnvironmentStringsW(b))
            return 0;
        unsigned cp[5];
        if (!IsValidCodePage(65001) || IsValidCodePage(99999) || !GetCPInfo(0, cp) || cp[0] != 4 ||
            !GetCPInfo(20127, cp) || cp[0] != 1 || GetCPInfo(99999, cp) || GetLastError() != 87)
            return 0;
        unsigned si[26];
        GetStartupInfoW(si);
        if (si[0] != sizeof si || si[15] || GetStdHandle((unsigned)-11) || GetACP() != 65001 || GetOEMCP() != 65001)
            return 0;
        char *line = GetCommandLineA();
        unsigned short *wide = GetCommandLineW();
        if (!line || !line[0] || !wide || line != GetCommandLineA() || wide != GetCommandLineW())
            return 0;
        for (unsigned i = 0; line[i]; ++i)
            if (line[i] != wide[i])
                return 0;
        _initterm(ctors, ctors + 4);
        if (_initterm_e(ectors, ectors + 2) || _initialize_onexit_table(table))
            return 0;
        _register_onexit_function(table, bye_a);
        _register_onexit_function(table, bye_b);
        void *encoded = EncodePointer(cs);
        if (encoded == cs || DecodePointer(encoded) != cs || !EncodePointer(0) || DecodePointer(EncodePointer(0)))
            return 0;
        __declspec(align(16)) word list[2] = {0x40002, 0x12340};
        if ((word)InterlockedFlushSList(list) != 0x12340 || list[0] != 0x50000 || list[1] ||
            InterlockedFlushSList(list))
            return 0;
        word srw = 1, cv = 2;
        InitializeSRWLock(&srw);
        InitializeConditionVariable(&cv);
        if (srw || cv || !InitializeCriticalSectionEx(cs, 4000, 0x1000000))
            return 0;
        creator = GetCurrentThreadId();
        if (!CreateThread(0, 0, init_worker, &worker_seen, 0, &thread_id) || !thread_id || worker_seen)
            return 0;
        DisableThreadLibraryCalls(module);
    }
    return 1;
}

__declspec(dllexport) word heap(word n)
{
    unsigned char *a = malloc(n), *b = calloc(n, 2);
    if (!a || !b)
        return 1;
    for (word i = 0; i < 2 * n; ++i)
        if (b[i])
            return 2;
    memset(a, 0x5a, n);
    memcpy(b, a, n);
    memmove(b + 1, b, n);
    if (memcmp(a, b + 1, n) || memchr(b, 0x5a, 2 * n) != b || b[n + 1] != 0)
        return 3;
    a = realloc(a, 4 * n);
    if (!a || a[n - 1] != 0x5a)
        return 4;
    free(b);
    void *c = malloc(n);
    __declspec(dllimport) void *LocalAlloc(unsigned, word);
    __declspec(dllimport) void *LocalFree(void *);
    __declspec(dllimport) void OutputDebugStringW(const unsigned short *);
    OutputDebugStringW(u"Win64 debug \u00e9\n");
    __declspec(dllimport) unsigned FormatMessageA(unsigned, const void *, unsigned, unsigned, void *, unsigned, void *);
    __declspec(dllimport) unsigned FormatMessageW(unsigned, const void *, unsigned, unsigned, void *, unsigned, void *);
    static const char ansi[] = "The specified module could not be found.\r\n";
    static const unsigned short wide[] = u"The specified module could not be found.\r\n";
    enum { message_len = sizeof wide / sizeof wide[0] - 1 };
    char *message = 0;
    if (FormatMessageA(0x1300, 0, 126, 0x409, &message, 0, 0) != message_len || !message ||
        strncmp(message, ansi, sizeof ansi) || LocalFree(message))
        return 59;
    unsigned short buffer[message_len + 1], *allocated = 0;
    if (FormatMessageW(0x1200, 0, 126, 0x409, buffer, message_len, 0) || GetLastError() != 122 ||
        FormatMessageW(0x1200, 0, 126, 0, buffer, message_len + 1, 0) != message_len ||
        FormatMessageW(0x1300, 0, 126, 0x409, &allocated, 96, 0) != message_len || !allocated)
        return 60;
    for (unsigned i = 0; i <= message_len; ++i)
        if (buffer[i] != wide[i] || allocated[i] != wide[i])
            return 58;
    if (LocalFree(allocated) || FormatMessageW(0x1200, 0, 0xfedcba98, 0x409, buffer, message_len + 1, 0) ||
        GetLastError() != 317)
        return 57;
    unsigned char *local = LocalAlloc(0, 64);
    if (!local)
        return 61;
    local[63] = 42;
    if (LocalFree(local) || LocalFree(0))
        return 62;
    local = LocalAlloc(0x40, 64);
    if (!local || local[63] || LocalFree(local) || LocalAlloc(2, 64))
        return 63;
    void *h = HeapAlloc(GetProcessHeap(), 8, 64);
    if (!h || ((unsigned char *)h)[63] || !HeapFree(GetProcessHeap(), 0, h))
        return 5;
    void *private = HeapCreate(0, 4096, 8192);
    unsigned char *p = HeapAlloc(private, 8, 13);
    if (!private || !p || p[12] || HeapSize(private, 0, p) != 13 || HeapFree(GetProcessHeap(), 0, p))
        return 6;
    p[12] = 9;
    p = HeapReAlloc(private, 8, p, 128);
    if (!p || p[12] != 9 || p[13] || p[127] || HeapSize(private, 0, p) != 128 ||
        HeapAlloc(private, 0, 8192) || !HeapDestroy(private) || HeapDestroy(private))
        return 7;
    free(a);
    free(c);
    free(0);
    return 100 + (c == b);
}

__declspec(dllexport) word strings(word x)
{
    static const char s[] = "relift:lifted";
    if (strlen(s) != 13 || strchr(s, ':') != s + 6 || strncmp(s, "relink", 4) || !strncmp(s, "relink", 5))
        return 1;
    if (ceilf(1.25f) != 2.0f)
        return 2;
    return x + 1;
}

__declspec(dllexport) word state(word code)
{
    if (code) {
        SetLastError((unsigned)code);
        *_errno() = (int)code + 1;
    }
    return GetLastError() * 1000 + *_errno();
}

__declspec(dllexport) word locks(word x)
{
    EnterCriticalSection(cs);
    EnterCriticalSection(cs);
    shared += x;
    LeaveCriticalSection(cs);
    LeaveCriticalSection(cs);
    AcquireSRWLockShared(&srw);
    word got = shared;
    ReleaseSRWLockShared(&srw);
    AcquireSRWLockExclusive(&srw);
    if (TryAcquireSRWLockExclusive(&srw))
        return 1;
    ReleaseSRWLockExclusive(&srw);
    int pending = 0;
    void *ctx = 0;
    if (!InitOnceBeginInitialize(&once, 0, &pending, &ctx))
        return 2;
    if (pending)
        InitOnceComplete(&once, 0, (void *)(word)0x7770);
    else if ((word)ctx != 0x7770)
        return 3;
    return got + lock_peer(x) * 0;
}

__declspec(dllexport) word module(word x)
{
    void *self = GetModuleHandleW(0);
    word (*fn)(word) = (word (*)(word))GetProcAddress(self, "strings");
    if (!self || !fn || GetProcAddress(self, "nothing") || GetLastError() != 127)
        return 1;
    long long f = 0, a = 0, b = 0;
    if (!QueryPerformanceFrequency(&f) || !QueryPerformanceCounter(&a) || !QueryPerformanceCounter(&b) || f <= 0 || b < a)
        return 2;
    if (!IsProcessorFeaturePresent(10))
        return 3;
    return fn(x) + inits * 0 + GetCurrentThreadId() * 0;
}

__declspec(dllexport) word math(word x)
{
    float f = (float)x / 4;
    if (sinf(0.f) != 0.f || cosf(0.f) != 1.f || powf(2.f, 10.f) != 1024.f || exp2f(3.f) != 8.f || log2f(8.f) != 3.f)
        return 1;
    if (log2(1024.0) != 10.0 || floor(-1.5) != -2.0 || floorf(f) != 2.f || roundf(2.5f) != 3.f || atanf(0.f) != 0.f ||
        tanf(0.f) != 0.f)
        return 2;
    unsigned long long t = GetTickCount64();
    if (!t || GetTickCount64() < t)
        return 3;
    void *cv = 0;
    WakeAllConditionVariable(&cv);
    WakeConditionVariable(&cv);
    unsigned short w[8];
    char back[8];
    if (MultiByteToWideChar(65001, 0, "relift", -1, w, 8) != 7 || w[2] != 'l' || w[6])
        return 4;
    if (WideCharToMultiByte(65001, 0, w, -1, back, 8, 0, 0) != 7 || strncmp(back, "relift", 7))
        return 5;
    if (MultiByteToWideChar(65001, 0, "relift", -1, 0, 0) != 7)
        return 6;
    return 100;
}

/* CPUID and the rep string instructions, as MSVC's memcpy and CRT probes use them. */
__declspec(dllexport) word strops(word poison)
{
    unsigned a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0), "c"(0));
    if (!a || !b)
        return 1;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1), "c"(0));
    if (!(d & (1u << 26)))
        return 2;
    static char src[64] = "lifted string ops", dst[64];
    char *si = src, *di = dst;
    word n = 18;
    __asm__ volatile("rep movsb" : "+S"(si), "+D"(di), "+c"(n) : : "memory");
    if (n || dst[7] != 's' || di != dst + 18)
        return 3;
    di = dst + 32;
    n = 8;
    __asm__ volatile("rep stosb" : "+D"(di), "+c"(n) : "a"(0x5a) : "memory");
    if (dst[39] != 0x5a || dst[40])
        return 4;
    di = src;
    n = ~0ull;
    __asm__ volatile("repne scasb" : "+D"(di), "+c"(n) : "a"(0) : "memory");
    if (~n - 1 != 17)
        return 5;
    /* repe cmpsb (strv computes its flags) and a segment load. */
    char *p = src, *q = dst;
    n = 6;
    __asm__ volatile("repe cmpsb" : "+S"(p), "+D"(q), "+c"(n) : : "memory", "cc");
    if (n != 0 || p != src + 6)
        return 6;
    unsigned short ss;
    __asm__ volatile("mov %%ss, %0; mov %0, %%ds" : "=r"(ss));
    if (poison) {
        di = (char *)poison;
        n = 4;
        __asm__ volatile("rep stosb" : "+D"(di), "+c"(n) : "a"(0) : "memory");
    }
    return 100;
}

/* MSVC STL mutex: _Mtx_try (2) is not recursive, _Mtx_recursive (0x100) is. */
__declspec(dllexport) word mutexes(word x)
{
    static __declspec(align(16)) unsigned char plain[80], rec[80];
    _Mtx_init_in_situ(plain, 2);
    _Mtx_init_in_situ(rec, 2 | 0x100);
    if (_Mtx_current_owns(plain) || _Mtx_lock(plain) || !_Mtx_current_owns(plain) || _Mtx_lock(rec) || _Mtx_lock(rec))
        return 1;
    _Mtx_unlock(rec);
    _Mtx_unlock(rec);
    _Mtx_unlock(plain);
    if (_Mtx_lock(plain))
        return 2;
    _Mtx_unlock(plain);
    if (x == 1)
        _Mtx_unlock(plain);
    if (x == 2) {
        _Mtx_lock(plain);
        _Mtx_lock(plain);
    }
    _Mtx_destroy_in_situ(plain);
    _Mtx_destroy_in_situ(rec);
    return 100;
}

/* getenv_s and wcscpy_s with the MSVC results: 0, EINVAL 22, ERANGE 34. */
__declspec(dllexport) word secure(word x)
{
    char buf[8] = "zzzzzzz";
    word need = 99;
    if (getenv_s(&need, buf, sizeof buf, "RELIFT_PROBE_VAR") || need != 4 || strncmp(buf, "abc", 4))
        return 1;
    if (getenv_s(&need, 0, 0, "RELIFT_PROBE_VAR") || need != 4)
        return 2;
    if (getenv_s(&need, buf, 3, "RELIFT_PROBE_VAR") != 34 || need != 4)
        return 3;
    if (getenv_s(&need, buf, sizeof buf, "RELIFT_PROBE_MISSING") || need || buf[0])
        return 4;
    if (getenv_s(&need, buf, sizeof buf, 0) != 22 || getenv_s(0, buf, sizeof buf, "X") != 22)
        return 5;
    unsigned short w[4], src[] = {'a', 'b', 'c', 0};
    if (wcscpy_s(w, 4, src) || w[2] != 'c' || w[3])
        return 6;
    if (x == 1)
        wcscpy_s(w, 3, src);
    if (x == 2)
        wcscpy_s(0, 4, src);
    return 100;
}

/* The type_info name list: an x64 SLIST of malloc'd entries, freed whole. */
__declspec(dllexport) word typeinfo(void)
{
    static __declspec(align(16)) word head[2];
    word *a = malloc(48), *b = malloc(48);
    if (!a || !b)
        return 1;
    b[0] = 0;
    a[0] = (word)b;
    head[0] = 2;
    head[1] = (word)a | 1;
    __std_type_info_destroy_list(head);
    if (head[0] || head[1])
        return 2;
    word *c = malloc(48), *d = malloc(48);
    if (!((c == a || c == b) && (d == a || d == b) && c != d))
        return 3;
    free(c);
    free(d);
    __std_type_info_destroy_list(head);
    return 100;
}

/* The MSVC CRT finds condition variables this way at start-up. */
__declspec(dllexport) word system(word x)
{
    void *k = GetModuleHandleW(u"api-ms-win-core-synch-l1-2-0.dll");
    if (!k || k != GetModuleHandleW(u"KERNEL32.DLL") || k != GetModuleHandleA("kernel32.dll"))
        return 1;
    void (*wake)(void *) = (void (*)(void *))GetProcAddress(k, "WakeAllConditionVariable");
    int (*sleep_cs)(void *, void *, unsigned) =
        (int (*)(void *, void *, unsigned))GetProcAddress(k, "SleepConditionVariableCS");
    if (!wake || !sleep_cs || GetProcAddress(k, "NotAKernelFunction") || GetLastError() != 127)
        return 2;
    if (GetModuleHandleW(u"d3d12.dll") || GetLastError() != 126)
        return 3;
    void *cv = 0;
    wake(&cv);
    if (x)
        sleep_cs(&cv, cs, 0);
    return 100;
}

__declspec(dllimport) word CreateMutexA(void *, int, const char *);
__declspec(dllimport) unsigned WaitForSingleObject(word, unsigned);
__declspec(dllimport) int ReleaseMutex(word);
__declspec(dllimport) int CloseHandle(word);

static int named_mutex_recursion(void)
{
    word one = CreateMutexA(0, 1, "fixture-named-mutex");
    if (!one || GetLastError())
        return 0;
    word two = CreateMutexA(0, 1, "fixture-named-mutex");
    return two && two != one && GetLastError() == 183 &&
           !WaitForSingleObject(two, 0) && ReleaseMutex(one) && CloseHandle(one) &&
           ReleaseMutex(two) && !ReleaseMutex(two) && GetLastError() == 288 &&
           CloseHandle(two) && WaitForSingleObject(two, 0) == ~0u && GetLastError() == 6;
}

static int named_mutex_lifetime(void)
{
    word one = CreateMutexA(0, 1, "fixture-named-mutex-scope");
    if (!one || GetLastError())
        return 0;
    word two = CreateMutexA(0, 0, "fixture-named-mutex-scope");
    if (!two || two == one || GetLastError() != 183 || !CloseHandle(one) || !CloseHandle(two))
        return 0;
    word fresh = CreateMutexA(0, 0, "fixture-named-mutex-scope");
    return fresh && !GetLastError() && !ReleaseMutex(fresh) && GetLastError() == 288 && CloseHandle(fresh);
}

/* How a DLL finds itself: its handle from one of its own addresses, then
 * its file name. */
__declspec(dllexport) word self(word x)
{
    if (!named_mutex_recursion())
        return 26;
    if (!named_mutex_lifetime())
        return 27;
    if (!worker_seen)
        return 24;
    void *asn = LoadLibraryW(L"C:\\Windows\\System32\\msasn1.dll");
    void *net = LoadLibraryW(L"cryptnet.dll"), *crypto = LoadLibraryW(L"CRYPTBASE.DLL");
    if (!asn || !net || !crypto || asn == net || crypto == net || asn == crypto ||
        GetProcAddress(asn, "WakeAllConditionVariable") || !FreeLibrary(asn) ||
        !FreeLibrary(net) || !FreeLibrary(crypto))
        return 25;
    void *peer = LoadLibraryW(L"PeEr.DLL");
    if (!peer || peer != GetModuleHandleW(L"peer.dll") || LoadLibraryW(L"other.dll"))
        return 20;
    word (*lock)(word) = (word (*)(word))GetProcAddress(peer, "lock_peer");
    if (!lock || lock(27) != 27 || GetProcAddress(peer, "LOCK_PEER") || !FreeLibrary(peer))
        return 21;
    void *h = 0, *k = 0;
    if (!GetModuleHandleExA(6, (const char *)&self, &h) || !h || h != GetModuleHandleW(0))
        return 1;
    if (RtlPcToFileHeader((void *)&self, &k) != h || k != h || RtlPcToFileHeader((void *)0x10, &k) || k)
        return 22;
    word base = 0;
    unsigned *unwind = RtlLookupFunctionEntry((word)&self, &base, 0);
    if (!unwind || base != (word)h || base + unwind[0] != (word)&self || unwind[1] <= unwind[0] ||
        !unwind[2] || RtlLookupFunctionEntry(0x10, &base, 0))
        return 23;
    if (!GetModuleHandleExW(6, (const unsigned short *)&inits, &k) || k != h)
        return 2;
    if (GetModuleHandleExA(6, (const char *)0x10, &k) || k || GetLastError() != 126)
        return 3;
    char a[260];
    unsigned n = GetModuleFileNameA(h, a, sizeof a);
    if (!n || n != strlen(a) || strncmp(a + n - 12, "services.dll", 12))
        return 4;
    unsigned short w[260];
    if (GetModuleFileNameW(h, w, 260) != n || w[n - 1] != 'l')
        return 5;
    if (GetModuleFileNameA(h, a, 4) != 4 || a[3] || GetLastError() != 122)
        return 6;
    return 100;
}

/* Path, string, environment and registry helpers of the CRT start-up. */
__declspec(dllexport) word paths(word x)
{
    __declspec(dllimport) word VerSetConditionMask(word, unsigned, unsigned char);
    __declspec(dllimport) int VerifyVersionInfoW(const void *, unsigned, word);
    __declspec(dllimport) unsigned GetSystemDirectoryW(unsigned short *, unsigned);
    static const unsigned short system[] = u"C:\\Windows\\System32";
    unsigned short dest[64];
    unsigned length = sizeof system / sizeof system[0];
    if (GetSystemDirectoryW(0, 0) != length || GetSystemDirectoryW(dest, length - 1) != length ||
        GetSystemDirectoryW(dest, length) != length - 1)
        return 55;
    for (unsigned i = 0; i < length; ++i)
        if (dest[i] != system[i])
            return 56;
    __declspec(dllimport) int GetLocaleInfoEx(const unsigned short *, unsigned, void *, int);
    unsigned lang = 0;
    if (GetLocaleInfoEx(u"!x-sys-default-locale", 0x20000001, &lang, 2) != 2 || lang != 0x409 ||
        GetLocaleInfoEx(u"", 0x20000001, &lang, 2) != 2 || lang != 0x7f ||
        GetLocaleInfoEx(0, 0x20000001, 0, 0) != 2 || GetLocaleInfoEx(0, 0x20000001, &lang, 1) ||
        GetLastError() != 122 || GetLocaleInfoEx(u"not-a-locale", 0x20000001, &lang, 2) || GetLastError() != 87)
        return 58;
    static unsigned version[71] = {284, 6, 3};
    word cond = VerSetConditionMask(VerSetConditionMask(0, 2, 3), 1, 3);
    if (cond != 27 || !VerifyVersionInfoW(version, 3, cond))
        return 51;
    version[1] = 10;
    if (VerifyVersionInfoW(version, 3, cond) || GetLastError() != 1150)
        return 52;
    version[2] = 0;
    if (!VerifyVersionInfoW(version, 3, cond) || VerifyVersionInfoW(version, 2, VerSetConditionMask(0, 2, 2)))
        return 53;
    if (VerifyVersionInfoW(version, 3, 0) || GetLastError() != 87)
        return 54;
    char drive[3], dir[64], name[16], ext[8];
    if (_splitpath_s("C:\\relift\\sub\\libxess.dll", drive, 3, dir, 64, name, 16, ext, 8) || strncmp(drive, "C:", 3) ||
        strncmp(dir, "\\relift\\sub\\", 13) || strncmp(name, "libxess", 8) || strncmp(ext, ".dll", 5))
        return 1;
    if (_splitpath_s("file", 0, 0, dir, 64, name, 16, 0, 0) || dir[0] || strncmp(name, "file", 5))
        return 2;
    if (_splitpath_s("C:\\a\\b.txt", drive, 3, dir, 2, name, 16, ext, 8) != 34 || dir[0])
        return 3;
    char buf[8];
    if (strcpy_s(buf, 8, "abc") || strcat_s(buf, 8, "def") || strncmp(buf, "abcdef", 7) || strcat_s(buf, 8, "gh") != 34 || buf[0])
        return 4;
    if (_stricmp("ReLiFt", "relift") || _stricmp("a", "B") >= 0 || atoi("  -42x") != -42)
        return 5;
    static const unsigned short w[] = {'a', '\\', 'b', '\\', 'c', '4', '2', 0}, bs[] = {'\\', 'c', 0};
    unsigned short *end;
    if (wcschr(w, '\\') != w + 1 || wcsrchr(w, '\\') != w + 3 || wcsstr(w, bs) != w + 3 || wcschr(w, 'z'))
        return 6;
    if (wcstol(w + 5, &end, 10) != 42 || end != w + 7)
        return 7;
    char *v = 0;
    word len = 0;
    if (_dupenv_s(&v, &len, "RELIFT_PROBE_VAR") || len != 4 || !v || strncmp(v, "abc", 4))
        return 8;
    free(v);
    if (_dupenv_s(&v, &len, "RELIFT_PROBE_MISSING") || v || len)
        return 9;
    static const unsigned short wname[] = {'R','E','L','I','F','T','_','P','R','O','B','E','_','V','A','R',0};
    unsigned short wv[8];
    if (_wgetenv_s(&len, wv, 8, wname) || len != 4 || wv[2] != 'c' || wv[3])
        return 10;
    static const unsigned short missing[] = {'C', ':', '\\', 'n', 'o', 0};
    if (_waccess(missing, 0) != -1 || *_errno() != 2)
        return 11;
    void *key = (void *)1;
    if (RegOpenKeyExA((void *)0xffffffff80000002ull, "SOFTWARE\\Intel", 0, 0x20019, &key) != 2 || key)
        return 12;
    key = (void *)0x1234;
    if (RegOpenKeyExW((void *)0xffffffff80000002ull, L"SOFTWARE\\Missing", 0, 0x20019, &key) != 2 || key)
        return 23;
    if (RegCloseKey((void *)0x1234) != 6)
        return 13;
    return 100;
}

__declspec(dllexport) word counters(void) { return inits * 1000 + exits; }
__declspec(dllexport) word finish(void) { _execute_onexit_table(table); DeleteCriticalSection(cs); return exits; }
__declspec(dllexport) word fail(void) { abort(); return 9; }
int _fltused;