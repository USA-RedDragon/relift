import os
import shlex
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


SWITCH = Path(__file__).resolve().parents[2] / "runtime/guests/switch"


def between(source, start, end):
    begin = source.index(start)
    return source[begin:source.index(end, begin)]


@unittest.skipIf(sys.platform == "win32", "needs a POSIX C compiler")
class SwitchBlockTraceTest(unittest.TestCase):
    def test_mutex_trace_distinguishes_owner_waker_and_deferred_signal(self):
        kobj = (SWITCH / "kobj.c").read_text()
        vk = (SWITCH / "nvn/nvn_vk.c").read_text()
        fields = between((SWITCH / "hos.h").read_text(), "    int64_t wake_ns;", "\n};")
        fixture = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef int rl_result;
typedef struct { uint64_t x[31]; } context;
typedef struct { context *ctx; } thread_runtime;
typedef struct { int type; } hos_kobj;
typedef struct hos_thread hos_thread;
struct hos_thread {
    uint64_t id, mutex_addr, cv_key;
    int wait_kind, wait_count, cv;
    hos_kobj obj, *wait_objs[1];
    thread_runtime *rt;
    hos_thread *mutex_owner;
    rl_result wait_result;
    bool woken;
    int park, sleeping, host_wait_depth;
    int64_t deadline, block_ns;
''' + fields + r'''
};
enum { HW_NONE, HW_SYNC, HW_MUTEX, HW_CONDVAR, HW_ARBITER, HW_SLEEP };
#define WAKE_QUEUE 4
static struct { int depth, n; hos_thread *q[WAKE_QUEUE]; } g_wq;
static struct { struct { bool free, fixed; } sched; } hos = {{true, false}};
static uint64_t g_wakes, g_host_wakes;
static int64_t now, delivered;
static hos_thread *current;
static hos_thread *hos_current(void) { return current; }
static int64_t mono_ns(void) { return now; }
static void hos_sched_ready(hos_thread *t) { (void)t; }
static void hos_sched_unready(hos_thread *t) { (void)t; }
static void hos_sched_run(hos_thread *t) { (void)t; }
static void hos_kobj_ref(hos_kobj *o) { (void)o; }
static void hos_kobj_unref(hos_kobj *o) { (void)o; }
static void pthread_cond_signal(int *cv) { (void)cv; delivered = now; }
static void hos_signal_now(void);
static char line[256];
static bool tline_on(void) { return true; }
static long tline_tid(void) { return 42; }
static void tline_put(const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    vsnprintf(line, sizeof line, format, ap);
    va_end(ap);
}
static void (*hos_block_span)(int64_t, int64_t, int64_t);
''' + between(kobj, "static void signal_thread(", "void hos_unlock(") + between(kobj, "void hos_signal(hos_thread", "void hos_cv_wait(") + between(kobj, "void hos_wake(hos_thread", "static void spin_hint(") + r'''
static bool wait_woken(hos_thread *t, int64_t timeout_ns)
{
    if (timeout_ns == 0) {
        now += 5;
        return false;
    }
    static context ctx = {.x = {[30] = 0xabc0}};
    static thread_runtime rt = {.ctx = &ctx};
    static hos_thread waker = {.id = 9, .rt = &rt};
    t->mutex_owner = &waker;
    t->sleeping = 1;
    current = &waker;
    now = 20;
    g_wq.depth = 1;
    hos_wake(t, 0);
    assert(delivered == 0 && g_wq.n == 1);
    now = 25;
    hos_signal(t);
    assert(delivered == 0 && g_wq.n == 1);
    now = 30;
    hos_signal_now();
    assert(delivered == 30 && t->park == 1);
    t->sleeping = 0;
    g_wq.depth = 0;
    now = 40;
    current = t;
    return true;
}
''' + between(kobj, "bool hos_block(hos_thread", "rl_result hos_wait_sync(") + between(vk, "void nvn_vk_tline_block(", "static void tline_block_hook(") + r'''
int main(void)
{
    hos_thread owner = {.id = 7};
    hos_thread waiter = {.id = 12, .wait_kind = HW_MUTEX, .mutex_addr = 0xf00, .mutex_owner = &owner};
    hos_block_span = nvn_vk_tline_block;
    current = &waiter;
    now = 10;
    assert(hos_block(&waiter, -1));
    puts(line);
    waiter.mutex_owner = NULL;
    assert(!hos_block(&waiter, 0));
    puts(line);
    waiter.wait_kind = HW_CONDVAR;
    waiter.cv_key = 0xbeef;
    assert(!hos_block(&waiter, 0));
    puts(line);
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "block-trace"
            subprocess.run(
                shlex.split(os.getenv("CC", "cc")) + ["-std=gnu11", "-Werror", "-x", "c", "-", "-o", exe],
                input=fixture, text=True, check=True,
            )
            output = subprocess.check_output([exe], text=True).splitlines()
        self.assertEqual([line for line in output if line], [
            "K 42 10 20 40 12 mutex f00 7 9 20 abc0",
            "K 42 40 45 45 12 mutex f00 0 0 0 0",
            "K 42 45 50 50 12 condvar f00 cv=beef timeout",
        ])


if __name__ == "__main__":
    unittest.main()
