/* Linux integration test for executable read-ahead through the real Switch loader. */
#include "loader.h"
#include <relift/window.h>

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

static int read_event[2], block_read[2];
static struct stat program_image, runtime_image;
static char observed;
static bool limited, hidden_cgroup, unreadable_max, cancel_read, saw_mountinfo, saw_parent_current, saw_unreadable_max;
static int active_fd = -1;

static void quit_timed_out(int sig)
{
    (void)sig;
    static const char msg[] = "quit did not cancel the active image read\n";
    (void)write(STDERR_FILENO, msg, sizeof msg - 1);
    _exit(1);
}

/* Fixture: a namespaced leaf is unlimited, but its parent has one byte left. */
__attribute__((visibility("default"))) FILE *fopen(const char *path, const char *mode)
{
    const char *text = NULL;
    if (limited || hidden_cgroup || unreadable_max) {
        if (!strcmp(path, "/proc/meminfo"))
            text = "MemAvailable: 128000000 kB\n";
        else if (!strcmp(path, "/proc/self/cgroup"))
            text = hidden_cgroup ? "0::/\n" : "0::/sandbox/group/leaf\n";
        else if (!strcmp(path, "/proc/self/mountinfo")) {
            text = hidden_cgroup ? "48 46 0:29 /.. /fixture rw - cgroup2 cgroup2 rw\n"
                                 : "48 46 0:29 /sandbox /fixture rw - cgroup2 cgroup2 rw\n";
            saw_mountinfo = true;
        } else if (!strcmp(path, "/fixture/group/leaf/cgroup.controllers"))
            text = "memory\n";
        else if (!strcmp(path, "/fixture/group/leaf/memory.max"))
            text = "max\n";
        else if (!strcmp(path, "/fixture/group/memory.max")) {
            if (unreadable_max) {
                saw_unreadable_max = true;
                errno = EACCES;
                return NULL;
            }
            text = "100000000\n";
        } else if (!strcmp(path, "/fixture/group/memory.current")) {
            text = "99999999\n";
            saw_parent_current = true;
        }
    }
    if (text)
        return fmemopen((void *)text, strlen(text), mode);
    FILE *(*real_fopen)(const char *, const char *) = dlsym(RTLD_NEXT, "fopen");
    return real_fopen(path, mode);
}

/* Observe reads against mapped image files without requiring strace or cold pages. */
__attribute__((visibility("default"))) ssize_t pread(int fd, void *buf, size_t count, off_t off)
{
    struct stat st;
    if (fstat(fd, &st) == 0) {
        char image = 0;
        if (st.st_dev == program_image.st_dev && st.st_ino == program_image.st_ino)
            image = 'P';
        else if (st.st_dev == runtime_image.st_dev && st.st_ino == runtime_image.st_ino)
            image = 'R';
        if (image) {
            if (cancel_read)
                __atomic_store_n(&active_fd, fd, __ATOMIC_RELAXED);
            if (write(read_event[1], &image, 1) != 1)
                _exit(2);
            if (cancel_read) {
                /* Replace only this I/O with a read that cannot complete until canceled. */
                read(block_read[0], &image, 1);
                _exit(2);
            }
        }
    }
    return syscall(SYS_pread64, fd, buf, count, off);
}

static int wait_for_read(void)
{
    struct pollfd p = { .fd = read_event[0], .events = POLLIN };
    int rc;
    do {
        rc = poll(&p, 1, 2000);
    } while (rc < 0 && errno == EINTR);
    if (rc == 1 && read(read_event[0], &observed, 1) != 1)
        _exit(2);
    return -1; /* Run inline; the intentionally missing guest module then exits. */
}

static uint64_t lifted_entry(rl_ctx *ctx, uint8_t *mem)
{
    (void)ctx;
    (void)mem;
    return 0;
}

int main(int argc, char **argv)
{
    limited = argc == 2 && !strcmp(argv[1], "cgroup");
    hidden_cgroup = argc == 2 && !strcmp(argv[1], "hidden-cgroup");
    unreadable_max = argc == 2 && !strcmp(argv[1], "unreadable-max");
    cancel_read = argc == 2 && !strcmp(argv[1], "cancel");
    Dl_info runtime;
    if (!dladdr((const void *)&rl_switch_main, &runtime) || stat(runtime.dli_fname, &runtime_image) ||
        stat("/proc/self/exe", &program_image) || pipe(read_event))
        return 2;
    bool expect_split = true;
#ifdef RL_PREFETCH_MONOLITHIC_TEST
    expect_split = false;
#endif
    const bool split = program_image.st_dev != runtime_image.st_dev || program_image.st_ino != runtime_image.st_ino;
    if (split != expect_split) {
        fputs("fixture did not have the expected runtime linkage\n", stderr);
        return 2;
    }
    const rl_window_backend window = { .name = "prefetch-test", .init = wait_for_read };
    const rl_switch_hook hook = { .name = "prefetch-test" };
    const rl_fn_entry fn = { .fn = lifted_entry };
    const rl_unit unit = { .fn_count = 1, .fns = &fn };
    const rl_unit *const units[] = { &unit };
    const rl_switch_program program = { .units = units, .unit_count = 1 };
    if (setenv(RL_WINDOW_ENV, "sdl3", 1))
        return 2;
    rl_window_set_backend(&window);
    if (cancel_read) {
        if (pipe(block_read) || signal(SIGALRM, quit_timed_out) == SIG_ERR)
            return 2;
        alarm(4);
    }
    if (rl_switch_add_hook(&hook) != 0 || rl_switch_main(&program, 0, NULL) != 1)
        return 2;
    alarm(0);
    if (cancel_read) {
        int fd = __atomic_load_n(&active_fd, __ATOMIC_RELAXED);
        if (observed != 'P' || fd < 0 || fcntl(fd, F_GETFD) != -1 || errno != EBADF) {
            fputs("quit did not close the active read-ahead file\n", stderr);
            return 1;
        }
        puts("quit canceled the active read and closed its file");
        return 0;
    }
    if (limited || hidden_cgroup || unreadable_max) {
        const char *why = limited ? "the parent cgroup's available memory"
                                  : hidden_cgroup ? "a hidden cgroup limit" : "an unreadable memory.max";
        struct pollfd p = { .fd = read_event[0], .events = POLLIN };
        if (observed || poll(&p, 1, 0) != 0 || !saw_mountinfo || (limited && !saw_parent_current) ||
            (unreadable_max && !saw_unreadable_max)) {
            fprintf(stderr, "read-ahead ignored %s\n", why);
            return 1;
        }
        printf("skipped read-ahead because of %s\n", why);
        return 0;
    }
    if (observed != 'P') {
        fprintf(stderr, "expected read-ahead of program executable; read %s\n",
                observed == 'R' ? "the runtime shared library" : "nothing");
        return 1;
    }
    puts(split ? "prefetched the executable from a split-runtime Switch launch"
               : "prefetched the executable from a monolithic Switch launch");
    return 0;
}
