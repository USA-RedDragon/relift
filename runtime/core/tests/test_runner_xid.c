/**
 * @file test_runner_xid.c
 * @brief The runner fails a test that faulted the GPU: an NVIDIA Xid in the kernel log laid to the test by its
 * child's pid or its time, with the line decoded.
 */
#include "runner.h"

#include <stdio.h>
#include <stdlib.h>
#if defined(__linux__) && !defined(__ANDROID__)
#include <sys/prctl.h>
#include <time.h>
#endif
#include <unistd.h>

#define XID_LINE(t, pid, name)                                                                                        \
    t " archlinux kernel: NVRM: Xid (PCI:0000:01:00): 69, pid=" pid ", name=" name ", Class Error: channel "            \
      "0x0000002e, Class 0000c797, Offset 00000274, Data 00000006, ErrorCode 00000132\n"

TEST(runner_lays_an_xid_to_the_test_by_its_pid_or_its_time)
{
    t_span spans[3] = { { 0, 100, 10.0, 11.0 }, { 1, 200, 11.0, 12.0 }, { 2, 300, 20.0, 21.0 } };
    char why[512];
    const char *next;
    /* By pid, wherever its time. */
    const char *a = "10.5 archlinux kernel: other line\n" XID_LINE("50.0", "200", "elsewhere");
    CHECK_EQ(t_xid_attribute(a, "switch_vk_tests", spans, 3, why, sizeof why, &next), 1);
    CHECK(strstr(why, "Xid 69") && strstr(why, "AMPERE_B") && strstr(why, "DRAW_VERTEX_ARRAY_BEGIN_END_B"));
    CHECK(strstr(why, "error code 0x132") && strstr(why, "data 0x6"));
    /* By time, only from a process of this program's name (a grandchild's pid is not a run's). */
    const char *b = XID_LINE("20.4", "999", "switch_vk_tests");
    CHECK_EQ(t_xid_attribute(b, "switch_vk_tests", spans, 3, why, sizeof why, &next), 2);
    CHECK_EQ(t_xid_attribute(b, "core_tests", spans, 3, why, sizeof why, &next), -1);
    /* Another program's fault outside every run is not a test's. */
    const char *c = XID_LINE("15.0", "999", "vulkan_native");
    CHECK_EQ(t_xid_attribute(c, "vulkan_native", spans, 3, why, sizeof why, &next), -1);
}

static bool record_probe_xid(void)
{
#if defined(__linux__) && !defined(__ANDROID__)
    const char *path = getenv("RELIFT_XID_TEST_LOG");
    if (path) {
        struct timespec at;
        char comm[16];
        if (clock_gettime(CLOCK_REALTIME, &at) || prctl(PR_GET_NAME, comm))
            return false;
        FILE *log = fopen(path, "wx");
        if (!log)
            return false;
        int n = fprintf(log, XID_LINE("%lld.%09ld", "1", "%s"), (long long)at.tv_sec, at.tv_nsec, comm);
        return fclose(log) == 0 && n > 0;
    }
#endif
    return true;
}

/** @brief A test that passes after a short while, for the runner's own run below. */
TEST(runner_xid_probe_passes_slowly)
{
    CHECK(record_probe_xid());
    usleep(300000);
}

TEST(runner_xid_probe_skips_slowly)
{
    CHECK(record_probe_xid());
    usleep(300000);
    t_skip("synthetic prerequisite");
}

TEST(runner_fails_a_test_that_faulted_the_gpu_even_if_it_skipped)
{
#if defined(__linux__) && !defined(__ANDROID__)
    char self[PATH_MAX];
    CHECK(rl_exe_path(self, sizeof self));
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "xid-klog-XXXXXX"));
    CHECK_EQ(setenv("RELIFT_XID_TEST_SELF", self, 1), 0);
    for (unsigned skip = 0; skip < 2; skip++) {
        const char *probe = skip ? "runner_xid_probe_skips_slowly" : "runner_xid_probe_passes_slowly";
        char path[PATH_MAX], fault[160], initial[160];
        int n = snprintf(path, sizeof path, "%s/%s", dir.path, probe);
        CHECK(n > 0 && (size_t)n < sizeof path);
        CHECK_EQ(setenv("RELIFT_XID_TEST_LOG", path, 1), 0);
        CHECK_EQ(setenv("RELIFT_XID_TEST_PROBE", probe, 1), 0);
        FILE *f = popen("unset RELIFT_TEST_NOFORK RELIFT_TEST_ONE; "
                        "RELIFT_TEST_XID=1 RELIFT_TEST_KLOG='IFS= read -r xid < \"$RELIFT_XID_TEST_LOG\" && "
                        "printf \"%s\\n\" \"$xid\" && :' "
                        "\"$RELIFT_XID_TEST_SELF\" \"$RELIFT_XID_TEST_PROBE\" 2>&1", "r");
        CHECK(f != NULL);
        char *out;
        size_t len;
        int err = t_read_pipe(f, &out, &len);
        int st = pclose(f);
        int code = st >= 0 && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
        snprintf(initial, sizeof initial, "%s %s (", skip ? "SKIP" : "ok  ", probe);
        snprintf(fault, sizeof fault, "FAIL %s faulted the GPU: NVIDIA Xid 69", probe);
        bool ok = !err && code == 1 && !memchr(out, 0, len) && strstr(out, initial) && strstr(out, fault) &&
                  strstr(out, "1 tests, 1 failed (filters:") && !strstr(out, "ALL TESTS SKIPPED") &&
                  !strstr(out, "GPU fault check incomplete");
        if (!ok) {
            fprintf(stderr, "%s: exit %d, wait status %d, read error %d, %zu bytes:\n", probe, code, st, err, len);
            if (len)
                fwrite(out, 1, len, stderr);
            fputc('\n', stderr);
            t_xid_environment();
        }
        free(out);
        CHECK(ok);
    }
    unsetenv("RELIFT_XID_TEST_PROBE");
    unsetenv("RELIFT_XID_TEST_SELF");
    unsetenv("RELIFT_XID_TEST_LOG");
#else
    t_skip("requires Linux kernel log attribution");
#endif
}
