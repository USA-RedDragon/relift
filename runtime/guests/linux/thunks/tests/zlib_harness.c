/**
 * @file zlib_harness.c
 * @brief The zlib scenario on the host through the generated thunks: guest
 * data in i386 layout in a guest window, each call framed as an i386 cdecl
 * call on a guest stack and run by its thunk, which calls the host's 64-bit
 * libz.so.1. Until the x86 CPU layer exists this file stands in for it: it
 * defines the tg_i386_* register functions over a small register file.
 */
#include "../tg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

/** @brief The registers a thunk touches. */
struct rl_ctx {
    uint32_t esp, eax, edx;
    uint8_t st0[10];
    int x87_depth;
};

/** @brief Guest window size; guest address 0 stays unmapped data (NULL). */
#define WINDOW (64u << 20)
/** @brief Top of the guest stack. */
#define STACK_TOP (WINDOW - 4096)
/** @brief The return address calls use; a thunk must return to it. */
#define RET_SENTINEL 0x0badc0deu

static uint8_t *mem;
static uint32_t brk_next = 0x10000;
static struct rl_ctx ctx;

uint32_t tg_i386_esp(rl_ctx *c) { return c->esp; }
void tg_i386_set_eax(rl_ctx *c, uint32_t v) { c->eax = v; }
void tg_i386_set_edx(rl_ctx *c, uint32_t v) { c->edx = v; }

void tg_i386_push_x87(rl_ctx *c, const uint8_t v[10])
{
    memcpy(c->st0, v, 10);
    c->x87_depth++;
}

uint64_t tg_i386_return(rl_ctx *c, uint8_t *m, uint32_t pop)
{
    uint32_t ret;
    memcpy(&ret, m + c->esp, 4);
    c->esp += 4 + pop;
    return ret;
}

uint32_t tg_guest_alloc(size_t n)
{
    uint32_t a = (brk_next + 15) & ~15u;
    if ((uint64_t)a + n > STACK_TOP - (1u << 20)) {
        fprintf(stderr, "harness: guest window full\n");
        exit(2);
    }
    brk_next = a + (uint32_t)n;
    memset(mem + a, 0, n);
    return a;
}

typedef uint32_t gaddr;

static gaddr galloc(size_t n)
{
    return tg_guest_alloc(n);
}

static uint8_t *gp(gaddr a)
{
    return mem + a;
}

extern const tg_lib tg_lib_z;

/** @brief Runs the thunk of name with i386 cdecl arguments; returns eax. */
static uint32_t call(const char *name, const uint32_t *args, unsigned n)
{
    rl_fn fn = NULL;
    for (uint32_t i = 0; i < tg_lib_z.count; i++)
        if (strcmp(tg_lib_z.fns[i].name, name) == 0)
            fn = tg_lib_z.fns[i].thunk;
    if (!fn) {
        fprintf(stderr, "harness: no thunk %s\n", name);
        exit(2);
    }
    uint32_t esp = (STACK_TOP - 4 * n) & ~15u;
    esp -= 4;
    uint32_t ret = RET_SENTINEL;
    memcpy(mem + esp, &ret, 4);
    memcpy(mem + esp + 4, args, 4 * n);
    ctx.esp = esp;
    ctx.eax = 0xcccccccc;
    uint64_t back = fn(&ctx, mem);
    if (back != RET_SENTINEL || ctx.esp != esp + 4) {
        fprintf(stderr, "harness: %s returned to %llx with esp %x (want %x)\n", name,
                (unsigned long long)back, ctx.esp, esp + 4);
        exit(2);
    }
    return ctx.eax;
}

#define CALL(name, ...)                                                                            \
    ({                                                                                             \
        const uint32_t a_[] = {0, __VA_ARGS__};                                                    \
        call(name, a_ + 1, sizeof a_ / 4 - 1);                                                     \
    })

/** @brief The i386 z_stream layout, written out independently of the generator. */
#define ZS_SIZE 56u
#define ZS_next_in 0
#define ZS_avail_in 4
#define ZS_total_in 8
#define ZS_next_out 12
#define ZS_avail_out 16
#define ZS_total_out 20
#define ZS_msg 24
#define ZS_data_type 44
#define ZS_adler 48

static uint32_t zc_zlibVersion(void) { return call("zlibVersion", NULL, 0); }
static uint32_t zc_zError(uint32_t e) { return CALL("zError", e); }
static uint32_t zc_get_crc_table(void) { return call("get_crc_table", NULL, 0); }
static uint32_t zc_crc32(uint32_t c, gaddr b, uint32_t n) { return CALL("crc32", c, b, n); }
static uint32_t zc_adler32(uint32_t c, gaddr b, uint32_t n) { return CALL("adler32", c, b, n); }
static uint32_t zc_crc32_combine(uint32_t a, uint32_t b, uint32_t n) { return CALL("crc32_combine", a, b, n); }
static uint32_t zc_adler32_combine(uint32_t a, uint32_t b, uint32_t n) { return CALL("adler32_combine", a, b, n); }
static uint32_t zc_compressBound(uint32_t n) { return CALL("compressBound", n); }
static uint32_t zc_compress2(gaddr d, gaddr dl, gaddr s, uint32_t n, uint32_t l) { return CALL("compress2", d, dl, s, n, l); }
static uint32_t zc_uncompress(gaddr d, gaddr dl, gaddr s, uint32_t n) { return CALL("uncompress", d, dl, s, n); }
static uint32_t zc_deflateInit_(gaddr s, uint32_t l, gaddr v, uint32_t sz) { return CALL("deflateInit_", s, l, v, sz); }
static uint32_t zc_deflateInit2_(gaddr s, uint32_t l, uint32_t m, uint32_t w, uint32_t ml, uint32_t st, gaddr v, uint32_t sz) { return CALL("deflateInit2_", s, l, m, w, ml, st, v, sz); }
static uint32_t zc_deflateBound(gaddr s, uint32_t n) { return CALL("deflateBound", s, n); }
static uint32_t zc_deflate(gaddr s, uint32_t f) { return CALL("deflate", s, f); }
static uint32_t zc_deflateEnd(gaddr s) { return CALL("deflateEnd", s); }
static uint32_t zc_deflateCopy(gaddr d, gaddr s) { return CALL("deflateCopy", d, s); }
static uint32_t zc_deflateParams(gaddr s, uint32_t l, uint32_t st) { return CALL("deflateParams", s, l, st); }
static uint32_t zc_inflateInit_(gaddr s, gaddr v, uint32_t sz) { return CALL("inflateInit_", s, v, sz); }
static uint32_t zc_inflateInit2_(gaddr s, uint32_t w, gaddr v, uint32_t sz) { return CALL("inflateInit2_", s, w, v, sz); }
static uint32_t zc_inflate(gaddr s, uint32_t f) { return CALL("inflate", s, f); }
static uint32_t zc_inflateEnd(gaddr s) { return CALL("inflateEnd", s); }

#include "zlib_scenario.h"

int main(void)
{
    mem = mmap(NULL, WINDOW, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (mem == MAP_FAILED) {
        perror("mmap");
        return 2;
    }
    scenario();
    return 0;
}
