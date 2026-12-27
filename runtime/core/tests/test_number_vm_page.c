#include "runner.h"

#include <stdlib.h>
#include <unistd.h>

static void check_page_promotion(bool identity)
{
    uint64_t real = rl_os_page_size();
    CHECK(real <= UINT32_MAX / 2);
    rl_guest_desc guest = { .name = "page-test", .page_size = real * 2, .address_bits = 40, .tick_hz = 1 };
    rl_cpu_desc cpu = { .name = "page-test", .ctx_size = sizeof(rl_ctx_common), .ctx_align = 8 };
    char value[32], expected[128];
    snprintf(value, sizeof value, "%llu", (unsigned long long)real);
    snprintf(expected, sizeof expected, "RELIFT_HOST_PAGE raised from %llu to %llu", (unsigned long long)real,
             (unsigned long long)guest.page_size);
    CHECK_EQ(setenv("RELIFT_HOST_PAGE", value, 1), 0);
    rl_config_load();
    CHECK_EQ(rl_core_init(&guest, &cpu), 0);
    int fds[2];
    CHECK_EQ(pipe(fds), 0);
    fflush(stderr);
    int saved = dup(STDERR_FILENO);
    CHECK(saved >= 0);
    CHECK(dup2(fds[1], STDERR_FILENO) >= 0);
    close(fds[1]);
    rl_vm vm;
    uint64_t lo = UINT64_C(0x8000000000);
    int result = identity ? rl_vm_init_identity(&vm, lo, lo + guest.page_size * 2, 0)
                          : rl_vm_init_size(&vm, guest.page_size * 2, 0);
    uint64_t effective = vm.host_page;
    if (result == 0)
        rl_vm_destroy(&vm);
    int second = identity ? rl_vm_init_identity(&vm, lo, lo + guest.page_size * 2, 0)
                          : rl_vm_init_size(&vm, guest.page_size * 2, 0);
    if (second == 0)
        rl_vm_destroy(&vm);
    fflush(stderr);
    CHECK(dup2(saved, STDERR_FILENO) >= 0);
    close(saved);
    char error[512] = { 0 };
    ssize_t n = read(fds[0], error, sizeof error - 1);
    close(fds[0]);
    CHECK_EQ(result, 0);
    CHECK_EQ(second, 0);
    CHECK_EQ(effective, guest.page_size);
    CHECK(n > 0);
    CHECK(strstr(error, expected) != NULL);
    CHECK(strchr(error, '\n') == strrchr(error, '\n'));
}

TEST(vm_configured_page_promotion_is_diagnosed)
{
    check_page_promotion(false);
}

#if defined(RL_NATIVE_EXEC)
TEST(vm_identity_keeps_low_guard_outside_guest_memory)
{
    const uint64_t lo = UINT64_C(0x8000000000), page = 0x4000;
    rl_guest_desc guest = { .name = "identity", .page_size = page, .address_bits = 40, .tick_hz = 1 };
    rl_cpu_desc cpu = { .name = "identity", .ctx_size = sizeof(rl_ctx_common), .ctx_align = 8 };
    CHECK_EQ(rl_core_init(&guest, &cpu), 0);
    rl_vm vm, collision;
    CHECK_EQ(rl_vm_init_identity(&vm, lo, lo + 2 * page, page), 0);
    CHECK(!rl_vm_contains(&vm, lo - 1, 2));
    CHECK_EQ(rl_vm_set(&vm, lo - page, page, RL_VM_RW, 1, RL_VM_FRESH), -1);
    CHECK_EQ(rl_vm_set(&vm, lo, page, RL_VM_RW, 1, RL_VM_FRESH), 0);
    volatile uint64_t *p = (volatile uint64_t *)(uintptr_t)lo;
    *p = 42;
    CHECK_EQ(rl_vm_init_identity(&collision, lo, lo + 2 * page, page), -1);
    uint64_t copy = 0;
    CHECK_EQ(rl_vm_kernel_read_checked(&vm, &copy, lo, sizeof copy), 0);
    CHECK_EQ(copy, 42);
    CHECK_EQ(rl_vm_kernel_write_checked(&vm, lo - sizeof copy, &copy, sizeof copy), -1);
    CHECK_EQ(*p, 42);
    rl_vm_destroy(&vm);
}

TEST(vm_identity_configured_page_promotion_is_diagnosed)
{
    check_page_promotion(true);
}
#endif
