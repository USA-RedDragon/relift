/** @file boundary.c
 * @brief Subprocess cases for boundary.py. Each runs in a fresh process.
 */
#include "core.h"
#include "quit.h"
#include <relift/finish.h>
#include <relift/window.h>
#include <relift/ports.h>
#include <relift/settings.h>
#include <signal.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef RL_TEST_GPU_FORWARD
#include "tg64.h"
#endif
#ifdef RL_TEST_EXEC_AFTER_REMAP
#include "hostio.h"
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>

int __real_execve(const char *path, char *const argv[], char *const envp[]);
int __wrap_execve(const char *path, char *const argv[], char *const envp[])
{
    /* Check the real syscall failure and let hio_exec handle it. stderr may
     * now name the guest file, so report the fixture result on stdout. */
    int rc = __real_execve(path, argv, envp);
    if (rc != -1 || errno != E2BIG)
        _exit(8);
    struct stat target, source;
    if (fstat(3, &target) || fstat(4, &source) || target.st_dev != source.st_dev || target.st_ino != source.st_ino)
        _exit(9);
    if (write(STDOUT_FILENO, "E2BIG\n", 6) != 6)
        _exit(10);
    errno = E2BIG;
    return rc;
}
#endif

/* One held control. Exercise the actual recorder without a window backend. */
static const char *recording;
const char *rl_setting_str(const char *key) { return !strcmp(key, "debug.input_record") ? recording : NULL; }
uint32_t rl_ports_count(void) { return 1; }
const char *rl_ports_id(uint32_t index) { return index == 0 ? "pad" : NULL; }
uint32_t rl_ports_control_count(const char *port) { return !strcmp(port, "pad"); }
const char *rl_ports_control_id(const char *port, uint32_t index)
{
    return !strcmp(port, "pad") && !index ? "a" : NULL;
}
float rl_ports_read(rl_control_ref ref) { return ref == 0 ? 1.0f : 0.0f; }
void rl_log(int level, const char *tag, const char *fmt, ...)
{
    (void)level;
    (void)tag;
    (void)fmt;
}

static void listener(void *user, rl_window *window, int event)
{
    (void)user;
    (void)window;
    (void)event;
}

static void terminal(void) { rl_finish_exit(47); }

static void unexpected_listener(void *user, rl_window *window, int event)
{
    (void)user;
    (void)window;
    (void)event;
    _exit(48);
}

static void blocked(void)
{
    if (kill(getpid(), SIGTERM))
        _exit(49);
    sleep(5); /* longer than the parent timeout, even if the watchdog fails */
    _exit(50);
}

static sem_t in_sink;

static void mark(void)
{
    if (write(STDERR_FILENO, "f", 1) != 1)
        _exit(80);
}

static void notify(void)
{
    mark();
    sem_post(&in_sink);
}

static void *owner(void *arg)
{
    (void)arg;
    rl_finish_exit(61);
}

static void nested_main(void)
{
    rl_finish_main(62);
    _exit(81); /* never resume guest cleanup after a terminal decision */
}

static void stuck(void)
{
    for (;;)
        pause();
}

static void noisy_stuck_sink(void)
{
    mark();
    stuck();
}

static void slow_window_close(void *user, rl_window *window, int event)
{
    if (event != RL_WINDOW_CLOSE || window != user)
        _exit(89);
    if (write(STDERR_FILENO, "b", 1) != 1 || sem_post(&in_sink))
        _exit(86);
    stuck();
}

static void late_listener(void *user, rl_window *window, int event)
{
    if (user || window || event != RL_WINDOW_CLOSE)
        _exit(89);
    if (write(STDERR_FILENO, "b", 1) != 1 || sem_post(&in_sink))
        _exit(86);
    if (usleep(500000) || write(STDERR_FILENO, "e", 1) != 1)
        _exit(87);
    stuck();
}

static void saving(void *user, rl_window *window, int event)
{
    (void)window;
    if (event != RL_WINDOW_CLOSE && event != RL_WINDOW_FOCUS_GAINED)
        _exit(85);
    if (write(STDERR_FILENO, "b", 1) != 1 || sem_post(&in_sink))
        _exit(86);
    if (!user)
        stuck();
    if (usleep(100000) || write(STDERR_FILENO, "e", 1) != 1)
        _exit(87);
}

static void *deliver(void *kind)
{
    if (kind)
        rl_window_emit(NULL, RL_WINDOW_FOCUS_GAINED);
    else
        rl_quit_request(143);
    return NULL;
}

static void *emit_close(void *window)
{
    rl_window_emit(window, RL_WINDOW_CLOSE);
    _exit(90);
}

static void nested_code(void) { (void)rl_finish_main(62); }

static void hold_cleanup(void)
{
    sem_post(&in_sink);
    stuck();
}

static void *request_owner(void *arg)
{
    (void)arg;
    rl_process_exit(63);
    _exit(84);
}

static void stale_hook(uint32_t code)
{
    (void)code;
    _exit(82);
}

int main(int argc, char **argv)
{
    if (argc != 2)
        return 1;
    if (!strcmp(argv[1], "locked")) {
        pthread_t t;
        flockfile(stdout);
        if (sem_init(&in_sink, 0, 0) || !rl_at_runtime_finish(notify) ||
            pthread_create(&t, NULL, owner, NULL) || sem_wait(&in_sink))
            return 2;
        rl_finish_exit(91); /* owner cannot flush until this thread returns */
    }
    if (!strcmp(argv[1], "queued")) {
        pthread_t t;
        if (sem_init(&in_sink, 0, 0) || !rl_at_runtime_finish(mark) || !rl_at_process_exit(hold_cleanup) ||
            pthread_create(&t, NULL, request_owner, NULL) || sem_wait(&in_sink))
            return 2;
        return rl_finish_main(64);
    }
    if (!strcmp(argv[1], "nested-code")) {
        if (!rl_at_runtime_finish(mark) || !rl_at_process_exit(nested_code))
            return 2;
        rl_process_exit(63);
    }
    if (!strcmp(argv[1], "nested")) {
        if (!rl_at_runtime_finish(mark) || !rl_at_process_exit(nested_main) || !rl_at_process_exit(terminal))
            return 2;
        rl_process_exit(63);
    }
    if (!strcmp(argv[1], "deadline-listener")) {
        if (sem_init(&in_sink, 0, 0) || !rl_at_runtime_finish(mark))
            return 2;
        rl_window_set_events(saving, NULL);
        rl_window_set_quit_grace(100);
        rl_quit_request(143);
        return 88;
    }
    if (!strcmp(argv[1], "stuck-window-close")) {
        pthread_t t;
        rl_window window = { 0 };
        rl_window_set_events(slow_window_close, &window);
        rl_window_set_quit_grace(100);
        if (sem_init(&in_sink, 0, 0) || !rl_at_runtime_finish(noisy_stuck_sink) ||
            pthread_create(&t, NULL, emit_close, &window) || sem_wait(&in_sink))
            return 2;
        rl_quit_request(42);
        stuck();
    }
    if (!strcmp(argv[1], "late-listener-stuck-sink")) {
        pthread_t t;
        rl_window_set_events(late_listener, NULL);
        rl_window_set_quit_grace(250);
        if (sem_init(&in_sink, 0, 0) || !rl_at_runtime_finish(noisy_stuck_sink) ||
            pthread_create(&t, NULL, deliver, NULL) || sem_wait(&in_sink))
            return 2;
        return rl_finish_main(42);
    }
    if (!strcmp(argv[1], "finish-during-listener") || !strcmp(argv[1], "event-outlives-finish")) {
        pthread_t t;
        bool event = !strcmp(argv[1], "event-outlives-finish");
        if (sem_init(&in_sink, 0, 0) || !rl_at_runtime_finish(mark))
            return 2;
        rl_window_set_events(saving, event ? NULL : &argc);
        rl_window_set_quit_grace(1000);
        if (pthread_create(&t, NULL, deliver, event ? &argc : NULL) || sem_wait(&in_sink))
            return 2;
        return rl_finish_main(42);
    }
    if (!strcmp(argv[1], "emergency") || !strcmp(argv[1], "stuck-sink")) {
        if (!rl_at_runtime_finish(mark) || !rl_at_runtime_finish(mark))
            return 2;
        if (argv[1][0] == 's') {
            if (!rl_at_runtime_finish(stuck))
                return 2;
        } else if (!rl_at_process_exit(stuck)) {
            return 2;
        }
        rl_window_set_quit_grace(100);
        rl_quit_request(143);
    }
    if (!strcmp(argv[1], "disabled")) {
        rl_input_record_frame(1);
        if (rl_finish_main(40) != 40)
            return 2;
        recording = "enabled";
        rl_input_record_frame(7);
        rl_input_record_frame(8);
        if (rl_finish_main(41) != 41)
            return 2;
        return access(recording, F_OK) == 0 ? 43 : 83;
    }
    if (!strcmp(argv[1], "listener")) {
        rl_set_exit_hook(stale_hook);
        rl_window_set_events(unexpected_listener, &argc);
        if (!rl_at_process_exit(terminal) || rl_finish_main(40) != 40)
            return 2;
        rl_window_emit(NULL, RL_WINDOW_FOCUS_GAINED);
        rl_window_set_quit_grace(100);
        rl_quit_request(143); /* no old listener, exit handler or hook */
    }
    if (!strcmp(argv[1], "owner")) {
        if (!rl_at_process_exit(terminal))
            return 2;
        rl_process_exit(46);
    }
    if (!strcmp(argv[1], "crt")) {
        if (atexit(terminal))
            return 2;
        return rl_finish_main(46);
    }
    if (!strcmp(argv[1], "signal")) {
        rl_window_set_events(unexpected_listener, NULL);
        rl_window_set_quit_grace(100);
        rl_window_quit_on_signals();
        if (atexit(blocked) || !rl_at_process_exit(terminal))
            return 2;
        return rl_finish_main(46);
    }
#ifdef RL_TEST_GPU_FORWARD
    if (!strcmp(argv[1], "gpu-forward")) {
        recording = argv[1];
        rl_input_record_frame(7);
        rl_input_record_frame(8);
        tg64_call k = { .nspill = sizeof k.spill / sizeof k.spill[0] };
        tg64_alloc(&k, TG64_ARENA + 1); /* too many large conversions in flight */
        return 5;
    }
#endif
#ifdef RL_TEST_EXEC_AFTER_REMAP
    if (!strcmp(argv[1], "exec-after-remap") || !strcmp(argv[1], "exec-with-remapped-stderr")) {
        rl_report_prepare();
        recording = "recorder";
        rl_input_record_frame(7);
        rl_input_record_frame(8);
        struct stat opened, on_disk;
        if (fstat(3, &opened) || stat(recording, &on_disk) || opened.st_dev != on_disk.st_dev ||
            opened.st_ino != on_disk.st_ino || open("guest", O_WRONLY | O_APPEND) != 4)
            return 6;
        /* Linux rejects an individual argv string this long with E2BIG. */
        static char oversized[2 * 1024 * 1024 + 1];
        memset(oversized, 'x', sizeof oversized - 1);
        char *exec_argv[] = { argv[0], oversized, NULL };
        char *exec_envp[] = { NULL };
        const int keep[][2] = { { 3, 4 }, { STDERR_FILENO, 4 } };
        hio_exec(argv[0], exec_argv, exec_envp, keep, !strcmp(argv[1], "exec-after-remap") ? 1 : 2, NULL);
        return 7; /* Only a failure after committing the remap may exit 127. */
    }
#endif
    if (!strcmp(argv[1], "ordinary") || !strcmp(argv[1], "watched")) {
        recording = argv[1];
        rl_input_record_frame(7);
        rl_input_record_frame(8);
        if (!strcmp(recording, "watched")) {
            rl_window_set_events(listener, NULL);
            rl_window_set_quit_grace(1000);
            rl_quit_request(143);
        }
        return rl_finish_main(42);
    }
    if (!strcmp(argv[1], "android")) {
        /* SDL_main returns to the app, not the C library. */
        for (int i = 0; i < 2; ++i) {
            recording = i ? "second" : "first";
            rl_input_record_frame(7);
            rl_input_record_frame(8);
            if (rl_finish_main(41 + i) != 41 + i)
                return 4;
        }
        return 43; /* distinguish returning twice from a terminal second exit */
    }
    return 3;
}