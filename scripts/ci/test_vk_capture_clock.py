import os
import shlex
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


RUNTIME = Path(__file__).resolve().parents[2] / "runtime"


@unittest.skipIf(sys.platform == "win32", "needs a POSIX C compiler")
class CaptureClockTest(unittest.TestCase):
    def test_window_skipped_presents_still_set_the_guest_clock_origin(self):
        source = (RUNTIME / "gpuapi/vk/vk_capture.c").read_text()
        regions = [
            source[source.index("static pthread_mutex_t g_cap_lock"):source.index("#define QUEUE_MAX")],
            source[source.index("void rl_vk_capture("):],
        ]
        calls = "return vkf_capture_due_guest(frame, elapsed);"
        preamble = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <pthread.h>
#include <limits.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <errno.h>
#define RL_VK_CAPTURE_ENV "RELIFT_VK_CAPTURE"
#define rl_log(...) ((void)0)
static uint64_t now;
static uint64_t rl_clock_ns(void) { return now; }
static void vkf_capture_flush(void) {}
static char path_seen[PATH_MAX + 64];
static bool rl_png_write_rgb(const char *path, uint32_t w, uint32_t h, const uint8_t *px, size_t stride, bool bgra)
{
    (void)w; (void)h; (void)px; (void)stride; (void)bgra;
    snprintf(path_seen, sizeof path_seen, "%s", path);
    return true;
}
'''
        probe = r'''
int main(void)
{
    uint64_t frame, elapsed;
    assert(setenv("RELIFT_VK_CAPTURE_WINDOW", "2-4", 1) == 0);
    rl_vk_capture("frames");
    vkf_capture_scene_layer();
    now = 70000000;
    assert(!present(&frame, &elapsed) && frame == 0);
    vkf_capture_scene();
    now += 5000000;
    assert(!present(&frame, &elapsed) && frame == 1);
    now += 5000000;
    assert(!present(&frame, &elapsed) && frame == 2);
    now += 5000000;
    assert(present(&frame, &elapsed) && frame == 3);
    assert(vkf_capture_write(frame, elapsed, 1, 1, NULL, 0, false));
    assert(strcmp(path_seen, "frames/frame-000003-00000015ms.png") == 0);
    assert(unsetenv("RELIFT_VK_CAPTURE_WINDOW") == 0);
    rl_vk_capture("frames");
    now = 90000000;
    assert(present(&frame, &elapsed) && frame == 0 && elapsed == 0);
    rl_vk_capture("frames");
    assert(vkf_capture_due(&frame) && frame == 0);
    assert(vkf_capture_write(frame, now, 1, 1, NULL, 0, false));
    assert(strcmp(path_seen, "frames/frame-000000-00000090ms.png") == 0);
}
'''
        fixture = preamble + "\n".join(regions) + "\n" + (
            f"static bool present(uint64_t *frame, uint64_t *elapsed) {{ {calls} }}\n"
        ) + probe
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "capture-clock"
            subprocess.run(
                shlex.split(os.getenv("CC", "cc")) + ["-std=gnu11", "-Werror", "-pthread", "-x", "c", "-", "-o", exe],
                input=fixture, text=True, check=True,
            )
            result = subprocess.run([exe], cwd=tmp, capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == "__main__":
    unittest.main()
