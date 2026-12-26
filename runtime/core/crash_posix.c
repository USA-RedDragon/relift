/**
 * @file crash_posix.c
 * @brief The crash handler on Linux and macOS: SIGSEGV, SIGBUS and SIGILL,
 * the host pc and frame pointer from the signal context, a frame-pointer
 * walk, and dladdr for host symbols.
 */
#if !defined(_WIN32)

#include "crash.h"

#include "fault_exit.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdatomic.h>
#include <time.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__linux__)
#include <sys/prctl.h>
#if !defined(__ANDROID__)
#include <elf.h>
#include <link.h>
#endif
#endif
#include <sys/resource.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <sys/ucontext.h>
#else
#include <ucontext.h>
#endif

/** @brief How far above the faulting sp a frame pointer may point. */
#define RL_CRASH_STACK_SPAN (64ull << 20)

static bool g_keep_core;
static int g_installed;

typedef struct host_regs {
    uintptr_t pc, sp, fp;
} host_regs;

static host_regs regs_of(void *uc)
{
    host_regs r = { 0, 0, 0 };
    ucontext_t *u = uc;
    if (!u)
        return r;
#if defined(RL_PS4_UCONTEXT) && defined(__x86_64__)
    const unsigned char *context = uc;
    memcpy(&r.pc, context + 0xe0, sizeof r.pc);
    memcpy(&r.sp, context + 0xf8, sizeof r.sp);
    memcpy(&r.fp, context + 0x88, sizeof r.fp);
#elif defined(__APPLE__) && defined(__aarch64__)
    r.pc = (uintptr_t)u->uc_mcontext->__ss.__pc;
    r.sp = (uintptr_t)u->uc_mcontext->__ss.__sp;
    r.fp = (uintptr_t)u->uc_mcontext->__ss.__fp;
#elif defined(__APPLE__) && defined(__x86_64__)
    r.pc = (uintptr_t)u->uc_mcontext->__ss.__rip;
    r.sp = (uintptr_t)u->uc_mcontext->__ss.__rsp;
    r.fp = (uintptr_t)u->uc_mcontext->__ss.__rbp;
#elif defined(__linux__) && defined(__x86_64__)
    r.pc = (uintptr_t)u->uc_mcontext.gregs[REG_RIP];
    r.sp = (uintptr_t)u->uc_mcontext.gregs[REG_RSP];
    r.fp = (uintptr_t)u->uc_mcontext.gregs[REG_RBP];
#elif defined(__linux__) && defined(__aarch64__)
    r.pc = (uintptr_t)u->uc_mcontext.pc;
    r.sp = (uintptr_t)u->uc_mcontext.sp;
    r.fp = (uintptr_t)u->uc_mcontext.regs[29];
#endif
    return r;
}

static int walk(host_regs r, uintptr_t *frames, int max)
{
    int n = 0;
    frames[n++] = r.pc;
    uintptr_t fp = r.fp;
    while (n < max && fp && (fp & 7) == 0 && fp >= r.sp && fp - r.sp < RL_CRASH_STACK_SPAN) {
        const uintptr_t *f = (const uintptr_t *)fp;
        uintptr_t next = f[0], ret = f[1];
        if (!ret)
            break;
        frames[n++] = ret;
        if (next <= fp)
            break;
        fp = next;
    }
    return n;
}

int rl_crash_walk_context(void *ucontext, uintptr_t *frames, int max)
{
    if (max <= 0)
        return 0;
    host_regs r = regs_of(ucontext);
    if (!r.pc)
        return 0;
    return walk(r, frames, max);
}

static const char *sig_name(int sig)
{
    switch (sig) {
    case SIGSEGV: return "SIGSEGV";
    case SIGBUS: return "SIGBUS";
    case SIGILL: return "SIGILL";
    default: return "signal";
    }
}

/**
 * @brief Keeps the kernel from writing a core file when the process ends on the signal the handler hands back. The
 * report is what a crash leaves; a game's address space is over 100 GiB reserved and tens of GiB touched, and
 * dumping it through a core handler takes minutes, in which the process looks hung. A limit of 1 byte (not 0) is the
 * one that also stops a dump piped to a handler program. RELIFT_CORE=1 keeps the dump.
 */
static void no_core(void)
{
    if (g_keep_core)
        return;
    struct rlimit none = { 1, 1 };
#if defined(__linux__)
    /* A hard zero limit blocks the change to 1, but does not stop a core_pattern pipe.
     * Keep the original terminating signal and suppress the dump after writing the report. */
    if (setrlimit(RLIMIT_CORE, &none) != 0)
        (void)prctl(PR_SET_DUMPABLE, 0L, 0L, 0L, 0L);
#else
    setrlimit(RLIMIT_CORE, &none);
#endif
}

typedef struct crash_record {
    host_regs regs;
    uintptr_t addr;
    pthread_t thread;
    const char *kind;
    void *guest_thread;
    bool has_addr;
} crash_record;

static int g_pipe[2];
static pid_t g_owner;
static atomic_flag g_reporting = ATOMIC_FLAG_INIT;
static atomic_int g_ready, g_done;
typedef void *(*thread_capture)(void);
static _Atomic(thread_capture) g_capture_thread;
static _Thread_local void *t_report_thread;
_Static_assert(ATOMIC_INT_LOCK_FREE == 2 && ATOMIC_POINTER_LOCK_FREE == 2, "crash handoff must be lock-free");
_Static_assert(sizeof(crash_record) <= PIPE_BUF, "crash record must fit in an atomic pipe write");

void rl_crash_set_thread_capture(void *(*fn)(void)) { atomic_store_explicit(&g_capture_thread, fn, memory_order_release); }
void *rl_crash_report_thread(void) { return t_report_thread; }

static void *reporter(void *unused)
{
    (void)unused;
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &mask, NULL);
    crash_record record;
    for (size_t pos = 0; pos < sizeof record;) {
        ssize_t n = read(g_pipe[0], (char *)&record + pos, sizeof record - pos);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return NULL;
        pos += (size_t)n;
    }
    if (!atomic_load_explicit(&g_ready, memory_order_acquire))
        return NULL;
    rl_crash_info ci = {0};
    ci.kind = record.kind;
    ci.addr = record.addr;
    ci.has_addr = record.has_addr;
    ci.pc = record.regs.pc;
    ci.sp = record.regs.sp;
    ci.nframes = walk(record.regs, ci.frames, RL_CRASH_MAX_FRAMES);
#if defined(__linux__)
    (void)pthread_getname_np(record.thread, ci.thread, sizeof ci.thread);
#endif
    t_report_thread = record.guest_thread;
    rl_crash_report(&ci);
    atomic_store_explicit(&g_done, 1, memory_order_release);
    return NULL;
}

static void start_reporter(void)
{
#if defined(__linux__)
    if (pipe2(g_pipe, O_CLOEXEC))
        return;
#else
    if (pipe(g_pipe))
        return;
    if (fcntl(g_pipe[0], F_SETFD, FD_CLOEXEC) || fcntl(g_pipe[1], F_SETFD, FD_CLOEXEC)) {
        close(g_pipe[0]);
        close(g_pipe[1]);
        return;
    }
#endif
    pthread_t worker;
    if (fcntl(g_pipe[1], F_SETFL, O_NONBLOCK) || pthread_create(&worker, NULL, reporter, NULL)) {
        close(g_pipe[0]);
        close(g_pipe[1]);
        return;
    }
    pthread_detach(worker);
    g_owner = getpid();
}

static void wait_for_report(void)
{
    struct timespec deadline, now;
    if (clock_gettime(CLOCK_MONOTONIC, &deadline))
        return;
    deadline.tv_sec += 3;
    while (!atomic_load_explicit(&g_done, memory_order_acquire)) {
        if (clock_gettime(CLOCK_MONOTONIC, &now) || now.tv_sec > deadline.tv_sec ||
            (now.tv_sec == deadline.tv_sec && now.tv_nsec >= deadline.tv_nsec))
            return;
        struct timespec delay = {0, 1000000};
        nanosleep(&delay, NULL);
    }
}

void rl_crash_signal_kind(int sig, void *siginfo, void *ucontext, const char *kind)
{
    no_core();
    if (atomic_flag_test_and_set_explicit(&g_reporting, memory_order_relaxed))
        return;
    siginfo_t *si = siginfo;
    crash_record record = {0};
    record.regs = regs_of(ucontext);
    record.addr = si ? (uintptr_t)si->si_addr : 0;
    record.has_addr = si && sig != SIGILL;
    if (!record.regs.pc)
        record.regs.pc = record.addr;
    record.kind = kind ? kind : sig_name(sig);
    record.thread = pthread_self();
    thread_capture capture = atomic_load_explicit(&g_capture_thread, memory_order_acquire);
    record.guest_thread = capture ? capture() : NULL;
    atomic_store_explicit(&g_ready, 1, memory_order_release);
    if (g_owner == getpid() && write(g_pipe[1], &record, sizeof record) == sizeof record) {
        wait_for_report();
        return;
    }
    char line[] = "[relift crash] reporter unavailable, host pc 0x0000000000000000\n";
    for (size_t i = 0; i < sizeof(uintptr_t) * 2; ++i)
        line[sizeof line - 3 - i] = "0123456789abcdef"[(record.regs.pc >> (4 * i)) & 15];
    rl_fault_write(line, sizeof line - 1);
}

void rl_crash_signal(int sig, void *siginfo, void *ucontext) { rl_crash_signal_kind(sig, siginfo, ucontext, NULL); }

static bool resend_after_default(const siginfo_t *si)
{
#ifdef __APPLE__
    (void)si;
    return true;
#else
    return si && si->si_code <= 0;
#endif
}

static void handler(int sig, siginfo_t *si, void *uc)
{
    rl_crash_signal(sig, si, uc);
    signal(sig, SIG_DFL);
    if (resend_after_default(si))
        raise(sig);
}

void rl_crash_install(void)
{
    if (g_installed)
        return;
    g_installed = 1;
    const char *keep = getenv("RELIFT_CORE");
    g_keep_core = keep && *keep && *keep != '0';
    start_reporter();
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGILL, &sa, NULL);
#if defined(__ANDROID__)
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
#else
    struct sigaction old;
    if (sigaction(SIGSEGV, NULL, &old) == 0 && !(old.sa_flags & SA_SIGINFO))
        sigaction(SIGSEGV, &sa, NULL);
    if (sigaction(SIGBUS, NULL, &old) == 0 && !(old.sa_flags & SA_SIGINFO))
        sigaction(SIGBUS, &sa, NULL);
#endif
}

bool rl_crash_os_symbolize(uintptr_t pc, char *buf, size_t n)
{
    Dl_info d;
    if (!dladdr((void *)pc, &d) || !d.dli_fname)
        return false;
    const char *base = strrchr(d.dli_fname, '/');
    base = base ? base + 1 : d.dli_fname;
    if (d.dli_sname && d.dli_saddr)
        snprintf(buf, n, "%s+0x%llx [%s]", d.dli_sname, (unsigned long long)(pc - (uintptr_t)d.dli_saddr), base);
    else
        snprintf(buf, n, "%s+0x%llx", base, (unsigned long long)(pc - (uintptr_t)d.dli_fbase));
    return true;
}

uintptr_t rl_crash_os_module_offset(const void *pc, const char **sym, uintptr_t *sym_off)
{
    Dl_info d;
    bool ok = dladdr(pc, &d) != 0;
    if (sym)
        *sym = ok && d.dli_sname ? d.dli_sname : NULL;
    if (sym_off)
        *sym_off = ok && d.dli_saddr ? (uintptr_t)pc - (uintptr_t)d.dli_saddr : 0;
    return ok && d.dli_fbase ? (uintptr_t)pc - (uintptr_t)d.dli_fbase : (uintptr_t)pc;
}

#if defined(__linux__) && !defined(__ANDROID__)
static char g_program_id[96];
static uintptr_t g_program_bias;

static int read_program_id(struct dl_phdr_info *info, size_t size, void *unused)
{
    (void)size;
    (void)unused;
    /* The main executable is the first image listed by the ELF loader. */
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        if (ph->p_type != PT_NOTE || ph->p_filesz > ph->p_memsz)
            continue;
        const uint8_t *p = (const uint8_t *)(info->dlpi_addr + ph->p_vaddr);
        size_t left = ph->p_filesz;
        while (left >= sizeof(ElfW(Nhdr))) {
            ElfW(Nhdr) note;
            memcpy(&note, p, sizeof note);
            p += sizeof note;
            left -= sizeof note;
            size_t ns = note.n_namesz, ds = note.n_descsz;
            if (ns > SIZE_MAX - 3 || ds > SIZE_MAX - 3)
                break;
            size_t name = (ns + 3) & ~(size_t)3, desc = (ds + 3) & ~(size_t)3;
            if (name > left || desc > left - name)
                break;
            if (note.n_type == NT_GNU_BUILD_ID && ns == 4 && memcmp(p, "GNU", 4) == 0 &&
                ds && ds <= (sizeof g_program_id - 1) / 2) {
                static const char hex[] = "0123456789abcdef";
                for (size_t j = 0; j < ds; ++j) {
                    g_program_id[2 * j] = hex[p[name + j] >> 4];
                    g_program_id[2 * j + 1] = hex[p[name + j] & 15];
                }
                g_program_bias = info->dlpi_addr;
                return 1;
            }
            p += name + desc;
            left -= name + desc;
        }
    }
    return 1;
}

__attribute__((constructor)) static void cache_program_id(void)
{
    dl_iterate_phdr(read_program_id, NULL);
}
#endif

bool rl_crash_os_program_id(char *buf, size_t n, uintptr_t *base)
{
#if defined(__linux__) && !defined(__ANDROID__)
    size_t len = strlen(g_program_id);
    if (!buf || !len || len >= n)
        return false;
    memcpy(buf, g_program_id, len + 1);
    if (base)
        *base = g_program_bias;
    return true;
#else
    (void)buf;
    (void)n;
    (void)base;
    return false;
#endif
}

__attribute__((noinline)) int rl_crash_capture(uintptr_t *frames, int max)
{
    uintptr_t fp = (uintptr_t)__builtin_frame_address(0);
    uintptr_t sp = (uintptr_t)&fp;
    int n = 0;
    while (n < max && fp && (fp & 7) == 0 && fp >= sp && fp - sp < RL_CRASH_STACK_SPAN) {
        const uintptr_t *f = (const uintptr_t *)fp;
        uintptr_t next = f[0], ret = f[1];
        if (!ret)
            break;
        frames[n++] = ret;
        if (next <= fp)
            break;
        fp = next;
    }
    return n;
}

void rl_crash_os_write(const char *s, size_t n)
{
    while (n) {
        ssize_t w = write(2, s, n);
        if (w <= 0)
            return;
        s += w;
        n -= (size_t)w;
    }
}

#endif