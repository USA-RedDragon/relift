/** @file libkernel.h
 *  @brief Linux-only backing for the direct-memory API used by the renderer test.
 */
#ifndef RELIFT_TEST_ORBIS_LIBKERNEL_H
#define RELIFT_TEST_ORBIS_LIBKERNEL_H

#include <assert.h>
#include <sys/mman.h>
#include <sys/types.h>

#define ORBIS_KERNEL_PROT_CPU_READ 1
#define ORBIS_KERNEL_PROT_CPU_RW 2
#define ORBIS_KERNEL_PROT_GPU_READ 16
#define ORBIS_KERNEL_PROT_GPU_WRITE 32
#define ORBIS_KERNEL_WB_ONION 0
#define ORBIS_KERNEL_WC_GARLIC 3

extern unsigned test_allocations;

static inline off_t sceKernelGetDirectMemorySize(void) { return 512 << 20; }

static inline int sceKernelAvailableDirectMemorySize(off_t lo, off_t hi, size_t align, off_t *base, size_t *size)
{
    assert(!align);
    *base = lo;
    *size = hi - lo;
    return 0;
}

static inline int sceKernelAllocateDirectMemory(off_t lo, off_t hi, size_t len, size_t align, int type, off_t *dm)
{
    assert(hi > lo && !(len % align) && (type == ORBIS_KERNEL_WB_ONION || type == ORBIS_KERNEL_WC_GARLIC));
    ++test_allocations;
    *dm = 0;
    return 0;
}

static inline int sceKernelMapDirectMemory(void **p, size_t len, int prot, int flags, off_t dm, size_t align)
{
    assert(prot == 51 && !flags && !dm && align);
    *p = mmap(*p, len, PROT_READ | PROT_WRITE, MAP_ANONYMOUS | MAP_PRIVATE | MAP_32BIT, -1, 0);
    return *p == MAP_FAILED;
}

static inline int sceKernelMunmap(void *p, size_t len)
{
    int rc = munmap(p, len);
    assert(!rc);
    return rc;
}

static inline int sceKernelReleaseDirectMemory(off_t dm, size_t len)
{
    assert(!dm && len && test_allocations);
    --test_allocations;
    return 0;
}

static inline void sceKernelUsleep(unsigned us) { (void)us; }

#endif
