#include "runner.h"

#include <stdlib.h>
#include <unistd.h>

#if defined(__linux__)
#include <sys/mman.h>
#endif

#if defined(RL_NATIVE_EXEC) && defined(__linux__) && defined(__x86_64__)
#include <sched.h>
#include <stdatomic.h>

static const _Alignas(16384) unsigned char linked_page[16384] = {
    0xb8, 42, 0, 0, 0, 0xc3, 'n', 'a', 'm', 'e', 0,
};

typedef struct linked_call {
    int (*entry)(void);
    atomic_bool ready, done;
} linked_call;

static void *call_linked_page(void *arg)
{
    linked_call *call = arg;
    do {
        if (call->entry() != 42)
            return call;
        atomic_store(&call->ready, true);
    } while (!atomic_load(&call->done));
    return NULL;
}

static void check_linked_page_read(bool concurrent)
{
    const uint64_t lo = UINT64_C(0x8000000000), page = sizeof linked_page;
    rl_guest_desc guest = { .name = "linked-page", .page_size = page, .address_bits = 40, .tick_hz = 1 };
    rl_cpu_desc cpu = { .name = "linked-page", .ctx_size = sizeof(rl_ctx_common), .ctx_align = 8 };
    CHECK_EQ(rl_core_init(&guest, &cpu), 0);
    rl_vm vm;
    CHECK_EQ(rl_vm_init_direct(&vm, lo, lo + page), 0);
    CHECK_EQ(rl_vm_set(&vm, lo, page, RL_VM_R | RL_VM_X, 1, RL_VM_FRESH), 0);
    CHECK_EQ(rl_vm_map_host_file(&vm, lo, linked_page, page, NULL, 0), 0);
    linked_call call = { .entry = (int (*)(void))(uintptr_t)lo };
    CHECK_EQ(call.entry(), 42);
    pthread_t worker;
    if (concurrent) {
        CHECK_EQ(pthread_create(&worker, NULL, call_linked_page, &call), 0);
        while (!atomic_load(&call.ready))
            sched_yield();
    }
    char text[5];
    bool matched = true;
    for (unsigned i = 0; i < (concurrent ? 4096u : 1u); i++)
        matched &= rl_vm_kernel_read_checked(&vm, text, lo + 6, sizeof text) == 0 && !memcmp(text, "name", sizeof text);
    if (concurrent) {
        atomic_store(&call.done, true);
        void *result;
        CHECK_EQ(pthread_join(worker, &result), 0);
        CHECK(result == NULL);
    }
    CHECK(matched);
    CHECK_EQ(call.entry(), 42);
    rl_vm_destroy(&vm);
}

static bool linked_page_rx(uint64_t address)
{
    FILE *maps = fopen("/proc/self/maps", "re");
    if (!maps)
        return false;
    char line[1024], perm[5];
    unsigned long long lo, hi;
    bool rx = false;
    while (fgets(line, sizeof line, maps)) {
        if (sscanf(line, "%llx-%llx %4s", &lo, &hi, perm) == 3 && address >= lo && address < hi) {
            rx = !strcmp(perm, "r-xp");
            break;
        }
    }
    fclose(maps);
    return rx;
}

static void check_linked_page_write(bool concurrent)
{
    const uint64_t lo = UINT64_C(0x8000000000), page = sizeof linked_page;
    rl_guest_desc guest = { .name = "linked-page", .page_size = page, .address_bits = 40, .tick_hz = 1 };
    rl_cpu_desc cpu = { .name = "linked-page", .ctx_size = sizeof(rl_ctx_common), .ctx_align = 8 };
    CHECK_EQ(rl_core_init(&guest, &cpu), 0);
    rl_vm vm;
    CHECK_EQ(rl_vm_init_direct(&vm, lo, lo + page), 0);
    CHECK_EQ(rl_vm_set(&vm, lo, page, RL_VM_R | RL_VM_X, 1, RL_VM_FRESH), 0);
    CHECK_EQ(rl_vm_map_host_file(&vm, lo, linked_page, page, NULL, 0), 0);
    linked_call call = { .entry = (int (*)(void))(uintptr_t)lo };
    CHECK_EQ(call.entry(), 42);
    CHECK(linked_page_rx(lo));
    pthread_t worker;
    if (concurrent) {
        CHECK_EQ(pthread_create(&worker, NULL, call_linked_page, &call), 0);
        while (!atomic_load(&call.ready))
            sched_yield();
    }
    uint32_t word = 0x12345678, actual = 1;
    int rc = 0;
    for (unsigned i = 0; i < (concurrent ? 4096u : 1u); i++) {
        rc = rl_vm_kernel_write_checked(&vm, lo + 16, &word, sizeof word);
        if (rc != -1)
            break;
    }
    if (concurrent) {
        atomic_store(&call.done, true);
        void *result;
        CHECK_EQ(pthread_join(worker, &result), 0);
        CHECK(result == NULL);
    }
    CHECK(linked_page_rx(lo));
    CHECK_EQ(rc, -1);
    CHECK_EQ(rl_vm_kernel_read_checked(&vm, &actual, lo + 16, sizeof actual), 0);
    CHECK_EQ(actual, 0);
    CHECK_EQ(call.entry(), 42);
    rl_vm_destroy(&vm);
}

static void check_linked_keep(bool partial)
{
    static const _Alignas(16384) unsigned char image[32768] = { 42, [16384] = 43 };
    const uint64_t lo = UINT64_C(0x8000000000), page = sizeof linked_page, text = lo + page;
    rl_guest_desc guest = { .name = "linked-page", .page_size = page, .address_bits = 40, .tick_hz = 1 };
    rl_cpu_desc cpu = { .name = "linked-page", .ctx_size = sizeof(rl_ctx_common), .ctx_align = 8 };
    CHECK_EQ(rl_core_init(&guest, &cpu), 0);
    rl_vm vm;
    CHECK_EQ(rl_vm_init_direct(&vm, lo, lo + 4 * page), 0);
    CHECK_EQ(rl_vm_set(&vm, lo, 4 * page, RL_VM_R | RL_VM_X, 1, RL_VM_FRESH), 0);
    CHECK_EQ(rl_vm_map_host_file(&vm, text, image, sizeof image, NULL, 0), 0);
    uint64_t start = partial ? text + page : text, len = partial ? page : sizeof image;
    CHECK_EQ(rl_vm_set(&vm, start, len, RL_VM_R, 2, RL_VM_KEEP), 0);
    unsigned char byte = 7;
    CHECK_EQ(rl_vm_kernel_write_checked(&vm, start, &byte, 1), -1);
    CHECK(!linked_page_rx(start));
    CHECK_EQ(*(const unsigned char *)(uintptr_t)start, partial ? 43 : 42);
    CHECK_EQ(linked_page_rx(text), partial);
    CHECK_EQ(rl_vm_set(&vm, lo, 4 * page, RL_VM_R | RL_VM_X, 3, RL_VM_KEEP), 0);
    CHECK(!linked_page_rx(lo));
    CHECK(!linked_page_rx(text + 2 * page));
    CHECK(linked_page_rx(text));
    CHECK(linked_page_rx(text + page));
    CHECK_EQ(rl_vm_kernel_write_checked(&vm, lo, &byte, 1), 0);
    CHECK_EQ(rl_vm_kernel_write_checked(&vm, text + 2 * page, &byte, 1), 0);
    CHECK_EQ(rl_vm_kernel_write_checked(&vm, text, &byte, 1), -1);
    CHECK_EQ(rl_vm_kernel_write_checked(&vm, text + page, &byte, 1), -1);
    CHECK_EQ(rl_vm_set(&vm, lo, 4 * page, RL_VM_RW, 3, RL_VM_KEEP), -1);
    CHECK(linked_page_rx(text));
    CHECK_EQ(rl_vm_query(&vm, lo).perm, RL_VM_R | RL_VM_X);
    CHECK_EQ(rl_vm_set(&vm, text, page, RL_VM_RW, 4, RL_VM_FRESH), 0);
    CHECK_EQ(*(const unsigned char *)(uintptr_t)text, 0);
    CHECK_EQ(rl_vm_kernel_write_checked(&vm, text, &byte, 1), 0);
    CHECK(linked_page_rx(text + page));
    CHECK_EQ(rl_vm_set(&vm, text + page, page, RL_VM_NONE, 0, RL_VM_DISCARD), 0);
    CHECK_EQ(rl_vm_query(&vm, text + page).linked_exec, 0);
    CHECK_EQ(rl_vm_set(&vm, text + page, page, RL_VM_RW, 4, RL_VM_FRESH), 0);
    CHECK_EQ(*(const unsigned char *)(uintptr_t)(text + page), 0);
    CHECK_EQ(rl_vm_kernel_write_checked(&vm, text + page, &byte, 1), 0);
    rl_vm_destroy(&vm);
}

TEST(vm_linked_keep_whole) { check_linked_keep(false); }
TEST(vm_linked_keep_partial) { check_linked_keep(true); }

TEST(vm_linked_keep_mismatch)
{
    static _Alignas(16384) unsigned char source[16384] = { 42 };
    const uint64_t lo = UINT64_C(0x8000000000), page = sizeof source;
    rl_guest_desc guest = { .name = "linked-page", .page_size = page, .address_bits = 40, .tick_hz = 1 };
    rl_cpu_desc cpu = { .name = "linked-page", .ctx_size = sizeof(rl_ctx_common), .ctx_align = 8 };
    CHECK_EQ(rl_core_init(&guest, &cpu), 0);
    rl_vm vm;
    CHECK_EQ(rl_vm_init_direct(&vm, lo, lo + page), 0);
    CHECK_EQ(rl_vm_set(&vm, lo, page, RL_VM_R | RL_VM_X, 1, RL_VM_FRESH), 0);
    source[0] = 43;
    CHECK_EQ(rl_vm_map_host_file(&vm, lo, source, page, NULL, 0), -1);
    CHECK(!linked_page_rx(lo));
    CHECK_EQ(rl_vm_query(&vm, lo).linked_exec, 0);
    CHECK_EQ(*(const unsigned char *)(uintptr_t)lo, 0);
    CHECK_EQ(rl_vm_kernel_write_checked(&vm, lo, source, 1), 0);
    CHECK_EQ(rl_vm_map_host_file(&vm, lo, linked_page, page, NULL, 0), 0);
    CHECK_EQ(rl_vm_map_host_file(&vm, lo, source, page, NULL, 0), -1);
    CHECK(linked_page_rx(lo));
    CHECK_EQ(rl_vm_query(&vm, lo).linked_exec, 1);
    CHECK_EQ(*(const unsigned char *)(uintptr_t)lo, linked_page[0]);
    CHECK_EQ(rl_vm_kernel_write_checked(&vm, lo, source, 1), -1);
    rl_vm_destroy(&vm);
}

TEST(vm_write_before_link_publication)
{
    const uint64_t lo = UINT64_C(0x8000000000), page = sizeof linked_page;
    rl_guest_desc guest = { .name = "linked-page", .page_size = page, .address_bits = 40, .tick_hz = 1 };
    rl_cpu_desc cpu = { .name = "linked-page", .ctx_size = sizeof(rl_ctx_common), .ctx_align = 8 };
    CHECK_EQ(rl_core_init(&guest, &cpu), 0);
    rl_vm vm;
    CHECK_EQ(rl_vm_init_direct(&vm, lo, lo + page), 0);
    CHECK_EQ(rl_vm_set(&vm, lo, page, RL_VM_R | RL_VM_X, 1, RL_VM_FRESH), 0);
    uint32_t word = 0x12345678, actual = 0;
    CHECK_EQ(rl_vm_kernel_write_checked(&vm, lo + 16, &word, sizeof word), 0);
    CHECK_EQ(rl_vm_kernel_read_checked(&vm, &actual, lo + 16, sizeof actual), 0);
    CHECK_EQ(actual, word);
    CHECK(!linked_page_rx(lo));
    rl_vm_destroy(&vm);
}

TEST(vm_write_preserves_linked_code)
{
    check_linked_page_write(false);
}

TEST(vm_write_preserves_running_linked_code)
{
    check_linked_page_write(true);
}

TEST(vm_read_preserves_linked_code)
{
    check_linked_page_read(false);
}

TEST(vm_read_preserves_running_linked_code)
{
    check_linked_page_read(true);
}

TEST(vm_checked_read_preserves_running_anonymous_rx)
{
    const uint64_t lo = UINT64_C(0x8000000000), page = sizeof linked_page;
    rl_guest_desc guest = { .name = "anonymous-rx", .page_size = page, .address_bits = 40, .tick_hz = 1 };
    rl_cpu_desc cpu = { .name = "anonymous-rx", .ctx_size = sizeof(rl_ctx_common), .ctx_align = 8 };
    CHECK_EQ(rl_core_init(&guest, &cpu), 0);
    rl_vm vm;
    CHECK_EQ(rl_vm_init_identity(&vm, lo, lo + page, page), 0);
    CHECK_EQ(rl_vm_set(&vm, lo, page, RL_VM_RW, 1, RL_VM_FRESH), 0);
    CHECK_EQ(rl_vm_kernel_write_checked(&vm, lo, linked_page, 11), 0);
    CHECK_EQ(rl_vm_set(&vm, lo, page, RL_VM_R | RL_VM_X, 1, RL_VM_KEEP), 0);
    CHECK_EQ(rl_vm_query(&vm, lo).linked_exec, 0);
    CHECK(linked_page_rx(lo));
    linked_call call = { .entry = (int (*)(void))(uintptr_t)lo };
    CHECK_EQ(call.entry(), 42);
    pthread_t worker;
    CHECK_EQ(pthread_create(&worker, NULL, call_linked_page, &call), 0);
    while (!atomic_load(&call.ready))
        sched_yield();
    const uint64_t before = vm.protect_calls;
    bool matched = true;
    for (unsigned i = 0; i < 4096; i++) {
        char text[5];
        matched &= rl_vm_kernel_read_checked(&vm, text, lo + 6, sizeof text) == 0 && !memcmp(text, "name", sizeof text);
    }
    atomic_store(&call.done, true);
    void *result;
    CHECK_EQ(pthread_join(worker, &result), 0);
    CHECK(result == NULL);
    CHECK(matched);
    CHECK_EQ(vm.protect_calls, before);
    CHECK_EQ(call.entry(), 42);
    rl_vm_destroy(&vm);
}

TEST(vm_checked_read_reports_missing_linked_read_only_page)
{
    const uint64_t lo = UINT64_C(0x8000000000), page = sizeof linked_page;
    rl_guest_desc guest = { .name = "linked-r", .page_size = page, .address_bits = 40, .tick_hz = 1 };
    rl_cpu_desc cpu = { .name = "linked-r", .ctx_size = sizeof(rl_ctx_common), .ctx_align = 8 };
    CHECK_EQ(rl_core_init(&guest, &cpu), 0);
    rl_vm vm;
    CHECK_EQ(rl_vm_init_direct(&vm, lo, lo + page), 0);
    CHECK_EQ(rl_vm_set(&vm, lo, page, RL_VM_R | RL_VM_X, 1, RL_VM_FRESH), 0);
    CHECK_EQ(rl_vm_map_host_file(&vm, lo, linked_page, page, NULL, 0), 0);
    CHECK(linked_page_rx(lo));
    CHECK_EQ(rl_vm_set(&vm, lo, page, RL_VM_R, 1, RL_VM_KEEP), 0);
    CHECK_EQ(rl_vm_query(&vm, lo).linked_exec, 1);
    CHECK(!linked_page_rx(lo));
    char text[5];
    CHECK_EQ(rl_vm_kernel_read_checked(&vm, text, lo + 6, sizeof text), 0);
    CHECK(memcmp(text, "name", sizeof text) == 0);
    CHECK(!linked_page_rx(lo));
    CHECK_EQ(munmap((void *)(uintptr_t)lo, page), 0);
    memcpy(text, "abcd", sizeof text);
    CHECK_EQ(rl_vm_kernel_read_checked(&vm, text, lo + 6, sizeof text), -1);
    CHECK(memcmp(text, "abcd", sizeof text) == 0);
    rl_vm_destroy(&vm);
}
#endif

#if defined(__linux__)
TEST(vm_checked_read_reports_missing_read_only_page)
{
    uint64_t page = rl_os_page_size();
    rl_guest_desc guest = { .name = "page-test", .page_size = page, .address_bits = 40, .tick_hz = 1 };
    rl_cpu_desc cpu = { .name = "page-test", .ctx_size = sizeof(rl_ctx_common), .ctx_align = 8 };
    CHECK_EQ(rl_core_init(&guest, &cpu), 0);
    rl_vm vm;
    CHECK_EQ(rl_vm_init_size(&vm, page, page), 0);
    CHECK_EQ(rl_vm_set(&vm, 0, page, RL_VM_R, 1, RL_VM_FRESH), 0);
    uint32_t value = 0x12345678u;
    CHECK_EQ(rl_vm_kernel_read_checked(&vm, &value, 0, sizeof value), 0);
    CHECK_EQ(value, 0);
    CHECK_EQ(munmap(vm.base, page), 0);
    value = 0x12345678u;
    CHECK_EQ(rl_vm_kernel_read_checked(&vm, &value, 0, sizeof value), -1);
    CHECK_EQ(value, 0x12345678u);
    rl_vm_destroy(&vm);
}
#endif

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
