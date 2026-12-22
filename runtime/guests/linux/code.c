/**
 * @file code.c
 * @brief The Linux guest's side of the code watch (docs/abi.md section 6.1):
 * which executable pages hold lifted code (FILE: bytes a module's file placed
 * where its code was lifted) and which hold anything else (RUN), kept up to
 * date across mmap, mprotect, mremap and munmap. CPU-independent.
 */
#include "linux_priv.h"

#include <string.h>

/** @brief True when segment s is executable. */
static bool seg_exec(const rl_linux_segment *s) { return s->perm == RL_LINUX_RX || s->perm == RL_LINUX_RWX; }

/** @brief True when the guest page at a was just filled from offset off of m's file and m's code was lifted for it there. */
static bool lifted_here(const rl_linux_module *m, uint64_t a, uint64_t off)
{
    if (!m || m->role == RL_LINUX_DATA)
        return false;
    for (uint32_t i = 0; i < m->segment_count; i++) {
        const rl_linux_segment *s = &m->segments[i];
        if (!seg_exec(s) || a + L_PAGE <= s->addr || a >= s->addr + s->mem_size)
            continue;
        if (a >= s->addr ? off == s->image_offset + (a - s->addr) : s->image_offset - off == s->addr - a)
            return true;
    }
    return false;
}

/**
 * @brief The code watch's compare (rl_cw_set_verify): whether the executable bytes of the executable and the program
 * interpreter on guest page [addr, addr+size) are the file's, which the build lifted.
 */
static bool lifted_bytes(uint64_t addr, uint64_t size)
{
    const rl_linux_program *p = lx.prog;
    bool any = false;
    for (uint32_t k = 0; p && k < p->module_count; k++) {
        const rl_linux_module *m = &p->modules[k];
        if (m->role != RL_LINUX_MAIN && m->role != RL_LINUX_INTERPRETER)
            continue;
        for (uint32_t i = 0; i < m->segment_count; i++) {
            const rl_linux_segment *s = &m->segments[i];
            if (!seg_exec(s))
                continue;
            uint64_t lo = s->addr > addr ? s->addr : addr;
            uint64_t hi = s->addr + s->mem_size < addr + size ? s->addr + s->mem_size : addr + size;
            if (lo >= hi)
                continue;
            if (!lx_ok(lo, hi - lo, RL_VM_R))
                return false;
            uint64_t off = lo - s->addr;
            uint64_t in_file = off < s->file_size ? s->file_size - off : 0;
            if (in_file > hi - lo)
                in_file = hi - lo;
            const uint8_t *g = rl_mem_base() + lo;
            if (memcmp(g, m->file + s->image_offset + off, in_file) != 0)
                return false;
            for (uint64_t j = in_file; j < hi - lo; j++)
                if (g[j])
                    return false;
            any |= lo < hi;
        }
    }
    return any;
}

int lx_code_init(rl_startup *tx, const rl_linux_program *p)
{
    rl_startup_watch *watch = rl_startup_watch_begin(tx, &lx.vm, lifted_bytes);
    if (!watch)
        return -1;
    for (uint32_t k = 0; k < p->module_count; k++) {
        const rl_linux_module *m = &p->modules[k];
        if (m->role != RL_LINUX_MAIN && m->role != RL_LINUX_INTERPRETER)
            continue;
        for (uint32_t i = 0; i < m->segment_count; i++) {
            const rl_linux_segment *s = &m->segments[i];
            if (!seg_exec(s) || !s->mem_size)
                continue;
            uint64_t lo = lx_page_down(s->addr), hi = lx_page_up(s->addr + s->mem_size);
            if (rl_startup_watch_file(watch, lo, hi - lo) != 0)
                return -1;
        }
    }
    return 0;
}

void lx_code_mapped(uint64_t at, uint64_t size, uint32_t prot, const rl_linux_module *from, uint64_t off)
{
    if (!(prot & L_PROT_EXEC)) {
        rl_cw_set(at, size, RL_CW_NONE);
        return;
    }
    for (uint64_t a = at; a < at + size; a += L_PAGE)
        rl_cw_set(a, L_PAGE, lifted_here(from, a, off + (a - at)) ? RL_CW_FILE : RL_CW_RUN);
}

void lx_code_protect(uint64_t addr, uint64_t size, uint32_t prot)
{
    for (uint64_t a = addr; a < addr + size; a += L_PAGE) {
        int kind = rl_cw_query(a).kind;
        if ((prot & L_PROT_EXEC) && kind == RL_CW_NONE)
            rl_cw_set(a, L_PAGE, RL_CW_RUN);
        else if (!(prot & L_PROT_EXEC) && kind == RL_CW_RUN)
            rl_cw_set(a, L_PAGE, RL_CW_NONE);
    }
}

void lx_code_unmapped(uint64_t addr, uint64_t size) { rl_cw_set(addr, size, RL_CW_NONE); }
