#include "runner.h"
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

struct rl_ctx { rl_ctx_common common; };
static uint64_t force_hit(rl_ctx *c, uint8_t *mem) { (void)c; (void)mem; return 0; }

TEST(force_miss_rejects_invalid_list_without_partial_application)
{
    static const char *bad[] = { "", "garbage", "-1", "10000000000000000", "1x", ",1", "1,", "1,,2", "1;2", "1,garbage" };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        int fds[2];
        CHECK_EQ(pipe(fds), 0);
        pid_t pid = fork();
        CHECK(pid >= 0);
        if (!pid) {
            close(fds[0]);
            dup2(fds[1], STDERR_FILENO);
            close(fds[1]);
            const rl_guest_desc guest = { .page_size = 1024, .address_bits = 16, .tick_hz = 1 };
            const rl_cpu_desc cpu = { .ctx_size = sizeof(struct rl_ctx), .ctx_align = 8, .common_offset = 0 };
            if (rl_core_init(&guest, &cpu) || rl_dispatch_reserve(0, 16) || rl_dispatch_set(1, force_hit))
                _exit(90);
            setenv("RELIFT_FORCE_MISS", bad[i], 1);
            struct rl_ctx c = { 0 };
            rl_dispatch_view(&c);
            _exit(0);
        }
        close(fds[1]);
        char error[1024] = { 0 };
        ssize_t n = read(fds[0], error, sizeof error - 1);
        close(fds[0]);
        int status;
        CHECK_EQ(waitpid(pid, &status, 0), pid);
        CHECK(WIFEXITED(status));
        CHECK_EQ(WEXITSTATUS(status), 2);
        CHECK(n > 0);
        CHECK(strstr(error, "RELIFT_FORCE_MISS") != NULL);
        CHECK(strstr(error, "18446744073709551615") != NULL);
        CHECK(strstr(error, "no function at") == NULL);
    }
}

TEST(force_miss_accepts_full_width_and_alpha_hex_lists)
{
    const rl_guest_desc guest = { .page_size = 1024, .address_bits = 16, .tick_hz = 1 };
    const rl_cpu_desc cpu = { .ctx_size = sizeof(struct rl_ctx), .ctx_align = 8, .common_offset = 0 };
    CHECK_EQ(rl_core_init(&guest, &cpu), 0);
    CHECK_EQ(rl_dispatch_reserve(0, 256), 0);
    CHECK_EQ(rl_dispatch_set(0, force_hit), 0);
    CHECK_EQ(rl_dispatch_set(0xab, force_hit), 0);
    CHECK_EQ(rl_dispatch_set(0xcd, force_hit), 0);
    CHECK_EQ(rl_dispatch_set(0x42, force_hit), 0);
    CHECK_EQ(setenv("RELIFT_FORCE_MISS", "0000000000000000000000000000000000000000000000000,ab,CD,0xffffffffffffffff,0X42", 1), 0);
    struct rl_ctx c = { 0 };
    rl_dispatch_view(&c);
    CHECK(rl_dispatch_find(0) == NULL);
    CHECK(rl_dispatch_find(0xab) == NULL);
    CHECK(rl_dispatch_find(0xcd) == NULL);
    CHECK(rl_dispatch_find(0x42) == NULL);
    rl_units_reset();
}

TEST(force_miss_reports_each_unmatched_address)
{
    int fds[2];
    CHECK_EQ(pipe(fds), 0);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (!pid) {
        close(fds[0]);
        dup2(fds[1], STDERR_FILENO);
        close(fds[1]);
        const rl_guest_desc guest = { .page_size = 1024, .address_bits = 16, .tick_hz = 1 };
        const rl_cpu_desc cpu = { .ctx_size = sizeof(struct rl_ctx), .ctx_align = 8, .common_offset = 0, .code_shift = 1 };
        if (rl_core_init(&guest, &cpu) || rl_dispatch_reserve(0, 16) || rl_dispatch_set(2, force_hit))
            _exit(90);
        setenv("RELIFT_FORCE_MISS", "0x001,0X20,2", 1);
        struct rl_ctx c = { 0 };
        rl_dispatch_view(&c);
        _exit(rl_dispatch_find(2) == NULL ? 0 : 91);
    }
    close(fds[1]);
    char output[4096] = { 0 };
    size_t used = 0;
    ssize_t n;
    while (used < sizeof output - 1 && (n = read(fds[0], output + used, sizeof output - 1 - used)) > 0)
        used += (size_t)n;
    close(fds[0]);
    int status;
    CHECK_EQ(waitpid(pid, &status, 0), pid);
    CHECK(WIFEXITED(status));
    CHECK_EQ(WEXITSTATUS(status), 0);
    CHECK(strstr(output, "RELIFT_FORCE_MISS: no dispatch slot for 0x001\n") != NULL);
    CHECK(strstr(output, "RELIFT_FORCE_MISS: no dispatch slot for 0X20\n") != NULL);
}

TEST(force_miss_accepts_long_lists)
{
    const rl_guest_desc guest = { .page_size = 1024, .address_bits = 16, .tick_hz = 1 };
    const rl_cpu_desc cpu = { .ctx_size = sizeof(struct rl_ctx), .ctx_align = 8, .common_offset = 0 };
    CHECK_EQ(rl_core_init(&guest, &cpu), 0);
    CHECK_EQ(rl_dispatch_reserve(0, 16), 0);
    CHECK_EQ(rl_dispatch_set(10, force_hit), 0);
    char list[6146];
    for (size_t i = 0; i < 2048; i++) {
        list[i * 3] = '1';
        list[i * 3 + 1] = '0';
        list[i * 3 + 2] = ',';
    }
    list[6144] = 'a';
    list[6145] = 0;
    CHECK_EQ(setenv("RELIFT_FORCE_MISS", list, 1), 0);
    struct rl_ctx c = { 0 };
    rl_dispatch_view(&c);
    CHECK(rl_dispatch_find(10) == NULL);
    rl_units_reset();
}
