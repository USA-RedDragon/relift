/** @file test_direct_delta.c
 * @brief Lifetime of the Linux host mapping for GPU-only direct memory.
 */
#include "orbis_int.h"
#include "runner.h"

#if defined(__linux__)
#include <errno.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static const uint64_t gpu = UINT64_C(0x200010000), tile = 65536;
static bool tracing, reject_full, discarded_after_unmap;
static unsigned attempts, temporary, removed;
static void *kept;
static unsigned backing_reads;
_Thread_local size_t test_orbis_reject_delta;
_Thread_local void (*test_orbis_before_pread)(void *);
_Thread_local void *test_orbis_before_pread_arg;
_Thread_local ssize_t (*test_orbis_pread_size)(size_t, off_t);

ssize_t __real_pread(int, void *, size_t, off_t);
ssize_t __wrap_pread(int, void *, size_t, off_t);

ssize_t __wrap_pread(int fd, void *dst, size_t size, off_t offset)
{
    if (tracing)
        backing_reads++;
    if (test_orbis_before_pread)
        test_orbis_before_pread(test_orbis_before_pread_arg);
    if (test_orbis_pread_size) {
        ssize_t n = test_orbis_pread_size(size, offset);
        if (n < 0)
            return -1;
        if ((size_t)n < size)
            size = (size_t)n;
    }
    return __real_pread(fd, dst, size, offset);
}

void *__real_mmap(void *, size_t, int, int, int, off_t);
void *__wrap_mmap(void *, size_t, int, int, int, off_t);
int __real_munmap(void *, size_t);
int __wrap_munmap(void *, size_t);
int __real_rl_shm_sparse_discard(rl_shm *, uint64_t, uint64_t);
int __wrap_rl_shm_sparse_discard(rl_shm *, uint64_t, uint64_t);

void *__wrap_mmap(void *hint, size_t len, int prot, int flags, int fd, off_t offset)
{
    if (test_orbis_reject_delta && len == test_orbis_reject_delta && !hint && fd >= 0 &&
        (flags & MAP_SHARED) && (prot & PROT_WRITE)) {
        test_orbis_reject_delta = 0;
        errno = ENOMEM;
        return MAP_FAILED;
    }
    if (!tracing || hint || fd < 0 || !(flags & MAP_SHARED) || !(prot & PROT_WRITE))
        return __real_mmap(hint, len, prot, flags, fd, offset);
    if (len != 2 * tile) {
        temporary++;
        return __real_mmap(hint, len, prot, flags, fd, offset);
    }
    attempts++;
    if (reject_full) {
        errno = ENOMEM;
        return MAP_FAILED;
    }
    kept = __real_mmap(hint, len, prot, flags, fd, offset);
    return kept;
}

int __wrap_munmap(void *addr, size_t len)
{
    int rc = __real_munmap(addr, len);
    if (tracing && !rc && addr == kept && len == 2 * tile) {
        removed++;
        kept = NULL;
    }
    return rc;
}

int __wrap_rl_shm_sparse_discard(rl_shm *s, uint64_t offset, uint64_t size)
{
    if (tracing && offset == tile && size == 2 * tile)
        discarded_after_unmap = removed && !kept;
    return __real_rl_shm_sparse_discard(s, offset, size);
}

static bool setup_delta(void)
{
    uint64_t out = rl_orbis_kernel_alloc(RL_ORBIS_PAGE);
    if (!out || rl_orbis_direct_allocate(tile, 3 * tile, 2 * tile, tile, 12, out + 8) ||
        !rl_orbis_write(out, &gpu, 8) || rl_orbis_reserve_range(out, 2 * tile, true, false, 0))
        return false;
    for (unsigned i = 0; i < 2; ++i) {
        uint64_t addr = gpu + i * tile;
        if (!rl_orbis_write(out, &addr, 8) || rl_orbis_direct_map_gpu(out, (2 - i) * tile))
            return false;
    }
    tracing = true;
    return true;
}

static bool publish_pair(void)
{
    uint8_t before[2] = { 0 }, after[2] = { 3, 5 }, got[2];
    uint64_t at = gpu + tile - 1;
    return !rl_orbis_compute_publish(at, before, after, 2, false) && !rl_orbis_read(at, got, 2) &&
           rl_orbis_agc_read(at, got, 2) && !memcmp(got, after, 2);
}

static bool release_pair(void)
{
    return !rl_orbis_munmap(gpu, tile) && !rl_orbis_munmap(gpu + tile, tile) &&
           !rl_orbis_direct_release(tile, 2 * tile);
}

TEST(orbis_delta_masks)
{
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    CHECK(setup_delta());
    uint64_t out = rl_orbis_kernel_alloc(RL_ORBIS_PAGE), cpu = 0;
    CHECK(out != 0);
    CHECK(rl_orbis_write(out, &cpu, 8));
    CHECK_EQ(rl_orbis_direct_map(out, 2 * tile, 3, 0, tile, tile), 0);
    CHECK(rl_orbis_read(out, &cpu, 8));
    uint8_t before[256 * 8 + 7], after[sizeof before], expected[sizeof before], got[sizeof before];
    for (size_t i = 0; i < sizeof before; ++i) {
        before[i] = (uint8_t)i;
        after[i] = before[i];
        if ((i / 8) & (1u << (i % 8)))
            after[i] ^= i & 1 ? 128 : 1;
        expected[i] = before[i] == after[i] ? 0x5a : after[i];
    }
    CHECK(rl_orbis_agc_write(gpu + 1, before, sizeof before));
    memset(got, 0x5a, sizeof got);
    CHECK(rl_orbis_write(cpu + tile + 1, got, sizeof got));
    CHECK(!rl_orbis_compute_publish(gpu + 1, before, after, sizeof before, false));
    CHECK(rl_orbis_read(cpu + tile + 1, got, sizeof got));
    CHECK(!memcmp(got, expected, sizeof got));
    CHECK_EQ(rl_orbis_munmap(cpu, 2 * tile), 0);
    CHECK(release_pair());
}

TEST(orbis_delta_backing_read)
{
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    CHECK(setup_delta());
    uint64_t out = rl_orbis_kernel_alloc(RL_ORBIS_PAGE), cpu = 0;
    CHECK(out != 0);
    CHECK(rl_orbis_write(out, &cpu, 8));
    CHECK_EQ(rl_orbis_direct_map(out, 2 * tile, 3, 0, tile, tile), 0);
    CHECK(rl_orbis_read(out, &cpu, 8));
    uint8_t before[4], got[4];
    uint64_t at = gpu + tile - 2;
    CHECK(rl_orbis_agc_read(at, before, 4));
    CHECK_EQ(backing_reads, 2);
    CHECK(!kept);
    CHECK(publish_pair());
    CHECK(rl_orbis_write(cpu + 2 * tile - 2, (uint8_t[]){ 11 }, 1));
    CHECK(rl_orbis_agc_read(at, before, 4));
    CHECK(!memcmp(before, (uint8_t[]){ 11, 3, 5, 0 }, 4));
    CHECK(rl_orbis_write(cpu + 1, (uint8_t[]){ 19 }, 1));
    CHECK(!rl_orbis_compute_publish(at, before, (uint8_t[]){ 11, 3, 13, 0 }, 4, false));
    CHECK(rl_orbis_agc_read(at, got, 4));
    CHECK(!memcmp(got, (uint8_t[]){ 11, 3, 13, 19 }, 4));
    CHECK_EQ(rl_orbis_munmap(gpu, tile), 0);
    CHECK(!rl_orbis_agc_read(at, got, 4));
    CHECK(rl_orbis_write(out, &gpu, 8));
    CHECK_EQ(rl_orbis_reserve_range(out, tile, true, false, 0), 0);
    CHECK_EQ(rl_orbis_direct_map_gpu(out, tile), 0);
    CHECK(rl_orbis_agc_read(gpu, got, 2));
    CHECK_EQ(got[0], 13);
    CHECK_EQ(got[1], 19);
    CHECK_EQ(backing_reads, 2);
    CHECK_EQ(rl_orbis_munmap(cpu, 2 * tile), 0);
    CHECK(release_pair());
}

TEST(orbis_delta_discard_order)
{
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    CHECK(setup_delta());
    uint8_t value = 0;
    CHECK(!rl_orbis_compute_publish(gpu, &value, &value, 1, false));
    CHECK_EQ(attempts, 0);
    CHECK(publish_pair());
    CHECK(publish_pair());
    CHECK(release_pair());
    CHECK(discarded_after_unmap);
    CHECK_EQ(attempts, 1);
    CHECK_EQ(temporary, 0);
    CHECK_EQ(removed, 1);
}

TEST(orbis_delta_reuse)
{
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    CHECK(setup_delta());
    CHECK(publish_pair());
    CHECK(release_pair());
    CHECK_EQ(removed, 1);
    CHECK(setup_delta());
    uint8_t got[2];
    CHECK(rl_orbis_agc_read(gpu + tile - 1, got, 2));
    CHECK_EQ(got[0] | got[1], 0);
    CHECK(publish_pair());
    CHECK_EQ(attempts, 2);
    CHECK(release_pair());
    CHECK_EQ(removed, 2);
}

TEST(orbis_delta_reset)
{
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    CHECK(setup_delta());
    CHECK(publish_pair());
    rl_orbis_direct_reset();
    CHECK_EQ(removed, 1);
    CHECK(!discarded_after_unmap);
}

TEST(orbis_delta_fallback)
{
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    CHECK(setup_delta());
    reject_full = true;
    CHECK(publish_pair());
    CHECK(attempts != 0);
    CHECK_EQ(temporary, 2);
    CHECK_EQ(backing_reads, 2);
    CHECK(!kept);
    CHECK(release_pair());
}

TEST(orbis_delta_fork)
{
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    CHECK(setup_delta());
    CHECK(publish_pair());
    pid_t child = fork();
    CHECK(child >= 0);
    if (!child) {
        uint8_t before = 3, after = 7;
        if (rl_orbis_compute_publish(gpu + tile - 1, &before, &after, 1, false))
            _exit(2);
        rl_orbis_direct_reset();
        _exit(attempts == 1 && removed == 1 ? 0 : 3);
    }
    int status;
    CHECK_EQ(waitpid(child, &status, 0), child);
    CHECK(WIFEXITED(status));
    CHECK_EQ(WEXITSTATUS(status), 0);
    uint8_t got;
    CHECK(rl_orbis_agc_read(gpu + tile - 1, &got, 1));
    CHECK_EQ(got, 7);
    CHECK(publish_pair());
    CHECK_EQ(attempts, 1);
    CHECK(release_pair());
}
#endif
