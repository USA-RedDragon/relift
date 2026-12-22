"""Inject Vulkan host-side readback failures on Linux without a Vulkan device."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile

runtime = Path(__file__).resolve().parents[2]
cc = shlex.split(os.environ.get("CC", "clang"))


def section(source, first, after):
    i = source.index(first)
    return source[i:source.index(after, i)]


def reader_lock(exe):
    source = r'''
#include "core.h"
#include "vkdev.h"
#include <relift/finish.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <unistd.h>

int __wrap_pthread_rwlock_rdlock(pthread_rwlock_t *lock)
{
    (void)lock;
    return EAGAIN;
}

void rl_log(int level, const char *tag, const char *fmt, ...)
{
    (void)level;
    fprintf(stderr, "%s: ", tag);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

static void sink(void) { (void)write(STDOUT_FILENO, "drained\n", 8); }

int main(void)
{
    if (!rl_at_runtime_finish(sink))
        return 2;
    rlvk_result r = rl_vkdev_read_begin(NULL, NULL);
    fprintf(stderr, "read_begin returned %d\n", r);
    return 3;
}
'''
    subprocess.run(cc + ["-std=c11", "-Wall", "-Wextra", "-Werror", "-D_GNU_SOURCE",
                         "-DRL_STATIC_RUNTIME", "-DRL_BUILDING_RUNTIME", "-Icore", "-Icore/include",
                         "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections,--wrap=pthread_rwlock_rdlock",
                         "-x", "c", "-", "core/vkdev.c", "core/finish.c", "-pthread", "-o", exe],
                   cwd=runtime, input=source, text=True, check=True, timeout=30)
    result = subprocess.run([exe], capture_output=True, timeout=2)
    assert result.returncode == 70, result
    assert result.stdout == b"drained\n" and b"cannot acquire the readback lock" in result.stderr, result
    print("PASS reader-lock EAGAIN: diagnosed, completed the runtime sink, and exited 70")


def placed_fallback(exe):
    nvn = runtime / "guests/switch/nvn"
    mirror = (nvn / "nvn_mirror.c").read_text()
    vk = (nvn / "nvn_vk.c").read_text()
    slot = vk[vk.index("static bool wait_slot(uint32_t s)\n{"):]
    first = "    bool all_placed =" if "    bool all_placed =" in slot else "    if (ok)\n        nvn_gpuprof_done(s);"
    marks = "bool" if "bool nvn_mirror_marks_take(" in mirror else "void"
    source = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <pthread.h>
#define WRITTEN_PAGE_BITS 64
#define VK_SUCCESS 0
#define VK_ERROR_DEVICE_LOST -4
#define RLVK_SUCCESS VK_SUCCESS
#define mi_init init
static void init(void) {}
static pthread_once_t mi_once = PTHREAD_ONCE_INIT;
static uint32_t bitmap[2];
static struct { uint32_t *pages_map; pthread_mutex_t lock; } mi = { bitmap, PTHREAD_MUTEX_INITIALIZER };
static struct { unsigned n; pthread_mutex_t lock; } placed = { 3, PTHREAD_MUTEX_INITIALIZER };
static struct {
    struct { bool all, overflow; unsigned n; uint64_t lo[1], hi[1]; } w;
} pending[1];
static bool no_memory, lost;
static unsigned touches, abandoned, done, callbacks, attempts, reader_calls;
static void *snapshot_alloc(size_t bytes) { ++attempts; return no_memory ? NULL : malloc(bytes); }
static int rl_vkdev_read_begin(void *d, void *b) {
    assert(!d && !b);
    ++reader_calls;
    return lost ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
}
static void rl_vkdev_read_end(void) { assert(!lost); }
#define malloc snapshot_alloc
''' + section(mirror, f"{marks} nvn_mirror_marks_take(", "void nvn_mirror_written_marked(") + r'''
#undef malloc
#define rl_vkdev_lost() lost
static void placed_marked(uint64_t bit, void *user) {
    assert(!user && bit == 1);
    ++callbacks;
    touches |= 2;
}
static void placed_written(uint64_t lo, uint64_t hi) {
    uint64_t pages[] = { 4096, 8192, 16384 };
    for (unsigned i = 0; i < placed.n; ++i)
        if (lo < pages[i] + 4096 && hi > pages[i])
            touches |= 1u << i;
}
static void nvn_gpuprof_done(unsigned s) { assert(!s); ++done; }
static void nvn_gpuprof_abandon(unsigned s) { assert(!s); ++abandoned; }
static void fault_report(void) { assert(lost); }
#define rl_log(...) ((void)0)
static int complete(unsigned s) {
    int vr = VK_SUCCESS;
    bool ok = true;
''' + section(slot, first, "    if (ok && pending[s].readback)") + r'''
    assert(ok == (vr == VK_SUCCESS));
    return vr;
}
int main(void) {
    pending[0].w.all = true;
    pending[0].w.n = 1;
    pending[0].w.lo[0] = 4096;
    pending[0].w.hi[0] = 8192;
    bitmap[0] = 2;
    no_memory = true;
    assert(complete(0) == VK_SUCCESS);
    assert(attempts == 1 && reader_calls == 0 && callbacks == 0 && bitmap[0] == 2);
    assert(touches == 7 && done == 1 && !abandoned);
    no_memory = false;
    lost = true;
    touches = 0;
    assert(complete(0) == VK_ERROR_DEVICE_LOST);
    assert(attempts == 2 && reader_calls == 1 && callbacks == 0 && bitmap[0] == 2);
    assert(touches == 0 && done == 1 && abandoned == 1);
    lost = false;
    assert(complete(0) == VK_SUCCESS);
    assert(attempts == 3 && reader_calls == 2 && callbacks == 1 && bitmap[0] == 0);
    assert(touches == 3 && done == 2 && abandoned == 1);
}
'''
    subprocess.run(cc + ["-std=c11", "-Wall", "-Wextra", "-Werror", "-x", "c", "-", "-pthread", "-o", exe],
                   input=source, text=True, check=True, timeout=30)
    subprocess.run([exe], check=True, timeout=2)
    print("PASS placed bitmap: allocation failure dirties all, loss stamps none, success keeps exact marks")


with tempfile.TemporaryDirectory() as directory:
    for case in sys.argv[1:] or ("reader", "placed"):
        {"reader": reader_lock, "placed": placed_fallback}[case](Path(directory) / case)
