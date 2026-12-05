/**
 * @file machine.c
 * @brief The GameCube machine: MEM1, the address map of CPU device
 * accesses, the UART buffer and the high-level boot of a DOL.
 */
#include "gc_int.h"

#include <stdlib.h>
#include <string.h>

rl_gc *rl_gc_create(void)
{
    rl_gc *m = calloc(1, sizeof *m);
    if (!m)
        return NULL;
    m->mem1 = calloc(1, RL_GC_MEM1_SIZE);
    if (!m->mem1) {
        free(m);
        return NULL;
    }
    m->owns_mem1 = true;
    return m;
}

rl_gc *rl_gc_create_on(uint8_t *mem1)
{
    rl_gc *m = calloc(1, sizeof *m);
    if (m)
        m->mem1 = mem1;
    return m;
}

void rl_gc_destroy(rl_gc *m)
{
    if (!m)
        return;
    free(m->uart);
    if (m->owns_mem1)
        free(m->mem1);
    free(m);
}

uint8_t *rl_gc_mem1(rl_gc *m) { return m->mem1; }

int64_t rl_gc_mem1_offset(uint32_t a, uint32_t n)
{
    uint32_t phys;
    switch (a >> 28) {
    case 0x0:
        /* The physical window: code running with translation off (the
         * exception vectors) reaches MEM1 here. relift does not model
         * translation, so it is memory in every mode. */
        phys = a;
        break;
    case 0x8:
        phys = a - RL_GC_MEM1_CACHED;
        break;
    case 0xC:
        phys = a - RL_GC_MEM1_UNCACHED;
        break;
    default:
        return -1;
    }
    if ((uint64_t)phys + n > RL_GC_MEM1_SIZE)
        return -1;
    return phys;
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

rl_gc_boot_err rl_gc_boot_dol(rl_gc *m, const uint8_t *dol, size_t len, uint32_t *entry)
{
    enum { HEADER = 0x100, SECTIONS = 18, TEXT = 7 };
    if (len < HEADER)
        return RL_GC_BOOT_SHORT;
    uint32_t e = be32(dol + 0xE0);
    bool entry_in_text = false;
    for (int i = 0; i < SECTIONS; i++) {
        uint32_t off = be32(dol + 4 * i), addr = be32(dol + 0x48 + 4 * i), size = be32(dol + 0x90 + 4 * i);
        if (size == 0)
            continue;
        if (off < HEADER || (uint64_t)off + size > len)
            return RL_GC_BOOT_SECTION_OUTSIDE_FILE;
        int64_t at = rl_gc_mem1_offset(addr, size);
        if (at < 0)
            return RL_GC_BOOT_OUTSIDE_MEM1;
        if (i < TEXT && e >= addr && e - addr < size)
            entry_in_text = true;
    }
    if (!entry_in_text)
        return RL_GC_BOOT_ENTRY;
    uint32_t bss = be32(dol + 0xD8), bss_size = be32(dol + 0xDC);
    if (bss_size && rl_gc_mem1_offset(bss, bss_size) < 0)
        return RL_GC_BOOT_OUTSIDE_MEM1;
    memset(m->mem1, 0, RL_GC_MEM1_SIZE);
    for (int i = 0; i < SECTIONS; i++) {
        uint32_t off = be32(dol + 4 * i), addr = be32(dol + 0x48 + 4 * i), size = be32(dol + 0x90 + 4 * i);
        if (size)
            memcpy(m->mem1 + rl_gc_mem1_offset(addr, size), dol + off, size);
    }
    /* Low-memory globals (YAGCD): boot magic, version, memory size, console
     * type (retail), arena top, simulated memory size, the clocks. */
    put_be32(m->mem1 + 0x20, 0x0D15EA5Eu);
    put_be32(m->mem1 + 0x24, 1);
    put_be32(m->mem1 + 0x28, RL_GC_MEM1_SIZE);
    put_be32(m->mem1 + 0x2C, 1);
    put_be32(m->mem1 + 0x34, 0x81700000u);
    put_be32(m->mem1 + 0xF0, RL_GC_MEM1_SIZE);
    put_be32(m->mem1 + 0xF8, RL_GC_BUS_HZ);
    put_be32(m->mem1 + 0xFC, RL_GC_CPU_HZ);
    *entry = e;
    return RL_GC_BOOT_OK;
}

uint8_t *rl_gc_lc(rl_gc *m) { return m->lc; }

static bool in_lc(uint32_t a, unsigned n) { return a >= RL_GC_LC_BASE && a - RL_GC_LC_BASE + n <= RL_GC_LC_SIZE; }

int rl_gc_lc_dma(rl_gc *m, uint32_t dmau, uint32_t dmal)
{
    if (!(dmal & 2u))
        return 0;
    uint32_t lines = (dmau & 0x1Fu) << 2 | (dmal >> 2 & 3u);
    if (lines == 0)
        lines = 128;
    uint32_t n = lines * 32u, mem = dmau & ~31u, lc = (dmal & ~31u) & (RL_GC_LC_SIZE - 1u);
    /* MEM_ADDR is a physical address; accept the cached and uncached views too. */
    uint32_t phys = mem >= RL_GC_MEM1_CACHED ? mem & 0x0FFFFFFFu : mem;
    if ((uint64_t)phys + n > RL_GC_MEM1_SIZE)
        return -1;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t k = (lc + i) & (RL_GC_LC_SIZE - 1u);
        if (dmal & 0x10u)
            m->lc[k] = m->mem1[phys + i];
        else
            m->mem1[phys + i] = m->lc[k];
    }
    return 0;
}

uint32_t rl_gc_read(rl_gc *m, uint32_t a, unsigned n)
{
    if (in_lc(a, n)) {
        uint32_t v = 0;
        for (unsigned i = 0; i < n; i++)
            v = v << 8 | m->lc[a - RL_GC_LC_BASE + i];
        return v;
    }
    if (n == 4 && (a & 3) == 0 && rl_gc_exi_owns(a))
        return rl_gc_exi_read(m, a);
    m->unmapped++;
    return 0;
}

void rl_gc_write(rl_gc *m, uint32_t a, unsigned n, uint32_t v)
{
    if (in_lc(a, n)) {
        for (unsigned i = 0; i < n; i++)
            m->lc[a - RL_GC_LC_BASE + i] = (uint8_t)(v >> (8 * (n - 1 - i)));
        return;
    }
    if (n == 4 && (a & 3) == 0 && rl_gc_exi_owns(a)) {
        rl_gc_exi_write(m, a, v);
        return;
    }
    m->unmapped++;
}

uint64_t rl_gc_unmapped(const rl_gc *m) { return m->unmapped; }

void rl_gc_set_uart(rl_gc *m, rl_gc_uart_fn *fn, void *user)
{
    m->uart_fn = fn;
    m->uart_user = user;
}

void rl_gc_uart_put(rl_gc *m, uint8_t b)
{
    if (m->uart_len == m->uart_cap) {
        size_t cap = m->uart_cap ? 2 * m->uart_cap : 256;
        uint8_t *p = realloc(m->uart, cap);
        if (!p)
            return;
        m->uart = p;
        m->uart_cap = cap;
    }
    m->uart[m->uart_len++] = b;
    if (m->uart_fn)
        m->uart_fn(m->uart_user, b);
}

const uint8_t *rl_gc_uart_bytes(const rl_gc *m, size_t *len)
{
    *len = m->uart_len;
    return m->uart;
}