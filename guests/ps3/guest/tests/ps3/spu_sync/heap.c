/**
 * @file heap.c
 * @brief newlib glue of spu_sync, a program with one PPU thread: sbrk over one
 * block from sys_memory_allocate, taken at the first call (defining
 * __librt_sbrk_r here keeps librt's sbrk.o, an mmapper heap behind a
 * spinlock, out of the link), and one reent structure for newlib's errno,
 * malloc and stdio state in place of newlib's thread-local one (as PSL1GHT's
 * lv2-prx-init.c does for modules). MIT, see NOTICE.md.
 */

#include <errno.h>
#include <reent.h>
#include <stddef.h>
#include <sys/memory.h>

#define HEAP_SIZE (4 * 1024 * 1024)

static char *heap_base;
static size_t heap_used;

void *__librt_sbrk_r(struct _reent *r, ptrdiff_t incr)
{
    char *at;

    if (!heap_base) {
        sys_mem_addr_t addr = 0;
        if (sysMemoryAllocate(HEAP_SIZE, SYS_MEMORY_PAGE_SIZE_1M, &addr)) {
            r->_errno = ENOMEM;
            return (void *)-1;
        }
        heap_base = (char *)(size_t)addr;
    }
    if (incr < 0 ? (size_t)-incr > heap_used : (size_t)incr > HEAP_SIZE - heap_used) {
        r->_errno = ENOMEM;
        return (void *)-1;
    }
    at = heap_base + heap_used;
    heap_used += incr;
    return at;
}

static struct _reent the_reent;
static int reent_ready;

struct _reent *__getreent(void)
{
    if (!reent_ready) {
        _REENT_INIT_PTR(&the_reent);
        reent_ready = 1;
    }
    return &the_reent;
}