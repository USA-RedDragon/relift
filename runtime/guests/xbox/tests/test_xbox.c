/**
 * @file test_xbox.c
 * @brief The Xbox layer: the memory map (RAM in both views, the device
 * windows), the export table and thunk binding, kernel calls of stdcall,
 * fastcall and cdecl exports with a fake guest stack, the first Rtl, Mm, Ke
 * and Hal exports, the stop at an unimplemented ordinal, and the dispatcher:
 * guest threads (test functions registered as lifted code) that wait on and
 * signal events, semaphores, mutants, timers and handles.
 */
#include "xbox_int.h"
#include "runner.h"

#include <relift/finish.h>

#include <stdio.h>
#include <string.h>

#define STACK 0x00008000u
#define RET 0x00011234u
#define BUF 0x00100000u

static rl_xbox *m;
static uint8_t *mem;
static char sink_text[4096];
static size_t sink_n;

static void sink(void *user, const char *bytes, size_t n)
{
    (void)user;
    if (sink_n + n < sizeof sink_text) {
        memcpy(sink_text + sink_n, bytes, n);
        sink_n += n;
        sink_text[sink_n] = 0;
    }
}

static rl_ctx *boot(void)
{
    if (rl_core_init(rl_xbox_guest(), rl_x86_cpu()) != 0)
        return NULL;
    m = rl_xbox_create();
    if (!m)
        return NULL;
    mem = rl_xbox_mem(m);
    rl_xbox_set_sink(m, sink, NULL);
    sink_n = 0;
    struct rl_thread *t = rl_thread_alloc();
    if (!t)
        return NULL;
    rl_thread_bind(t);
    t->ctx->r[4] = STACK;
    return t->ctx;
}

static uint64_t call(rl_ctx *c, uint32_t ordinal, const uint32_t *args, unsigned n)
{
    c->r[4] = STACK;
    for (unsigned i = n; i-- > 0;) {
        c->r[4] -= 4u;
        rl_st32(mem, c->r[4], args[i]);
    }
    c->r[4] -= 4u;
    rl_st32(mem, c->r[4], RET);
    return rl_xbox_kcall(c, mem, ordinal);
}

static void put_str(uint32_t at, const char *s) { memcpy(mem + at, s, strlen(s) + 1); }

enum { SHA_GUEST_SIZE = 116, SHA_GUEST_INPUT = 0x00400000, SHA_GUEST_DIGEST = BUF + 0x400 };

static void sha_init_at(rl_ctx *c, uint32_t ctx)
{
    rl_st8(mem, ctx - 1u, 0xa5u);
    rl_st8(mem, ctx + SHA_GUEST_SIZE, 0x5au);
    CHECK_EQ(call(c, 335, (const uint32_t[]){ctx}, 1), RET);
}

static void sha_append(rl_ctx *c, uint32_t ctx, uint32_t input, uint32_t size)
{
    CHECK_EQ(call(c, 336, (const uint32_t[]){ctx, input, size}, 3), RET);
}

static void sha_expect(rl_ctx *c, uint32_t ctx, const char *hex)
{
    static const char digit[] = "0123456789abcdef";
    rl_st8(mem, SHA_GUEST_DIGEST + 20u, 0x5au);
    CHECK_EQ(call(c, 337, (const uint32_t[]){ctx, SHA_GUEST_DIGEST}, 2), RET);
    char actual[41];
    for (unsigned i = 0; i < 20; i++) {
        const uint8_t b = rl_ld8(mem, SHA_GUEST_DIGEST + i);
        actual[2u * i] = digit[b >> 4];
        actual[2u * i + 1u] = digit[b & 15u];
    }
    actual[40] = 0;
    CHECK(strcmp(actual, hex) == 0);
    CHECK_EQ(rl_ld8(mem, SHA_GUEST_DIGEST + 20u), 0x5au);
    CHECK_EQ(rl_ld8(mem, ctx - 1u), 0xa5u);
    CHECK_EQ(rl_ld8(mem, ctx + SHA_GUEST_SIZE), 0x5au);
}

TEST(xcsha_matches_the_sha1_known_answers)
{
    rl_ctx *c = boot();
    CHECK(c);
    const uint32_t ctx = BUF + 1u;
    sha_init_at(c, ctx);
    sha_append(c, ctx, 0, 0);
    sha_expect(c, ctx, "da39a3ee5e6b4b0d3255bfef95601890afd80709");

    sha_init_at(c, ctx);
    memcpy(mem + SHA_GUEST_INPUT, "abc", 3);
    sha_append(c, ctx, SHA_GUEST_INPUT, 3);
    sha_expect(c, ctx, "a9993e364706816aba3e25717850c26c9cd0d89d");

    sha_init_at(c, ctx);
    const char long_input[] = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    memcpy(mem + SHA_GUEST_INPUT, long_input, sizeof long_input - 1u);
    sha_append(c, ctx, SHA_GUEST_INPUT, sizeof long_input - 1u);
    sha_expect(c, ctx, "84983e441c3bd26ebaae4aa1f95129e5e54670f1");

    sha_init_at(c, ctx);
    memset(mem + SHA_GUEST_INPUT, 'a', 1000000);
    const uint32_t input = RL_XBOX_RAM_MIRROR + SHA_GUEST_INPUT;
    sha_append(c, ctx, input, 63);
    sha_append(c, ctx, input + 63u, 2);
    sha_append(c, ctx, input + 65u, 1000000u - 65u);
    sha_expect(c, ctx, "34aa973cd4c4daa4f61eeb2bdbad27316534016f");
    rl_xbox_destroy(m);
}

TEST(xcsha_guest_contexts_can_interleave_and_be_copied)
{
    rl_ctx *c = boot();
    CHECK(c);
    const uint32_t first = BUF + 1u, second = BUF + 0x101u, copy = BUF + 0x201u;
    sha_init_at(c, first);
    sha_init_at(c, second);
    memset(mem + SHA_GUEST_INPUT, 'a', 67);
    memcpy(mem + SHA_GUEST_INPUT + 67u, "bc", 2);
    sha_append(c, first, SHA_GUEST_INPUT, 66);
    sha_append(c, second, SHA_GUEST_INPUT + 66u, 2);
    sha_append(c, first, SHA_GUEST_INPUT + 66u, 1);
    rl_st8(mem, copy - 1u, 0xa5u);
    rl_st8(mem, copy + SHA_GUEST_SIZE, 0x5au);
    memcpy(mem + copy, mem + first, SHA_GUEST_SIZE);
    sha_append(c, copy, SHA_GUEST_INPUT + 68u, 1);
    sha_append(c, second, SHA_GUEST_INPUT + 68u, 1);
    sha_append(c, first, SHA_GUEST_INPUT + 67u, 1);
    sha_expect(c, second, "a9993e364706816aba3e25717850c26c9cd0d89d");
    sha_expect(c, copy, "b415caa1f5f5c5da8ff1db8b7e6207b9089a1b3b");
    sha_expect(c, first, "de07c32d2e738ea06070d8591215010df7c1b7b7");
    rl_xbox_destroy(m);
}

TEST(interrupt_setup_records_fields_without_delivering_an_interrupt)
{
    rl_ctx *c = boot();
    CHECK(c);
    const uint32_t object = BUF + 0x40u, vector = 0x35u, irql = 21u;
    const uint32_t routine = 0x30000u, context = 0x12345678u;
    CHECK_EQ(call(c, 44, (const uint32_t[]){5, BUF}, 2), RET);
    CHECK_EQ(c->r[0], vector);
    CHECK_EQ(rl_ld8(mem, BUF), irql);
    CHECK_EQ(call(c, 109, (const uint32_t[]){object, routine, context, vector, irql, 1, 0}, 7), RET);
    CHECK_EQ(rl_ld32(mem, object), routine);
    CHECK_EQ(rl_ld32(mem, object + 4u), context);
    CHECK_EQ(rl_ld32(mem, object + 8u), vector);
    CHECK_EQ(rl_ld8(mem, object + 0x0cu), irql);
    CHECK_EQ(rl_ld8(mem, object + 0x0du), 0);
    CHECK_EQ(rl_ld8(mem, object + 0x0eu), 1);
    CHECK_EQ(call(c, 98, (const uint32_t[]){object}, 1), RET);
    CHECK_EQ(c->r[0], 1);
    CHECK_EQ(rl_ld8(mem, object + 0x0du), 1);
    CHECK_EQ(c->pend.kind, RL_PEND_NONE);
    rl_xbox_destroy(m);
}

TEST(ram_is_mirrored_at_0x80000000)
{
    CHECK(boot());
    rl_st32(mem, 0x00123450u, 0xA5A55A5Au);
    CHECK_EQ(rl_ld32(mem, 0x80123450u), 0xA5A55A5Au);
    rl_st32(mem, 0x83FFFFFCu, 0x01020304u);
    CHECK_EQ(rl_ld32(mem, 0x03FFFFFCu), 0x01020304u);
    CHECK(rl_xbox_is_ram(0x00010000u, 0x1000));
    CHECK(rl_xbox_is_ram(0x80000000u, RL_XBOX_RAM_SIZE));
    CHECK(!rl_xbox_is_ram(0x04000000u, 1));
    CHECK(!rl_xbox_is_ram(0x03FFFFFFu, 2));
    CHECK(!rl_xbox_is_ram(RL_XBOX_NV2A, 4));
    rl_vm *vm = rl_xbox_vm(m);
    CHECK(vm->size == 1ull << 32);
    rl_xbox_destroy(m);
}

TEST(device_windows_are_reserved_with_no_access)
{
    CHECK(boot());
    rl_vm *vm = rl_xbox_vm(m);
    const uint32_t windows[] = {RL_XBOX_NV2A, RL_XBOX_APU, RL_XBOX_OHCI0, RL_XBOX_OHCI1, RL_XBOX_FLASH};
    for (size_t w = 0; w < sizeof windows / sizeof windows[0]; w++) {
        bool found = false;
        for (uint32_t i = 0; i < vm->count; i++) {
            const rl_vm_block *b = &vm->blocks[i];
            if (b->addr <= windows[w] && windows[w] < b->addr + b->size) {
                CHECK_EQ(b->perm, RL_VM_NONE);
                CHECK_EQ(b->tag, 4);
                found = true;
            }
        }
        CHECK(found);
    }
    rl_xbox_destroy(m);
}

TEST(a_title_image_loads_at_0x10000_and_its_pages_are_taken)
{
    CHECK(boot());
    uint8_t image[0x2100];
    for (size_t i = 0; i < sizeof image; i++)
        image[i] = (uint8_t)i;
    CHECK(rl_xbox_load_image(m, RL_XBOX_TITLE_BASE, image, sizeof image));
    CHECK_EQ(mem[0x10000u + 0x20FFu], 0xFF);
    CHECK_EQ(mem[0x80010005u], 5);
    CHECK_EQ(m->kind[0x10], XB_PG_IMAGE);
    CHECK_EQ(m->kind[0x12], XB_PG_IMAGE);
    CHECK_EQ(m->kind[0x13], XB_PG_FREE);
    CHECK(!rl_xbox_load_image(m, 0x03FFF000u, image, sizeof image));
    rl_xbox_destroy(m);
}

TEST(the_export_table_names_every_ordinal_and_conventions)
{
    CHECK(strcmp(rl_xbox_export_name(1), "AvGetSavedDataAddress") == 0);
    CHECK(strcmp(rl_xbox_export_name(49), "HalReturnToFirmware") == 0);
    CHECK(strcmp(rl_xbox_export_name(165), "MmAllocateContiguousMemory") == 0);
    CHECK(strcmp(rl_xbox_export_name(378), "MmDbgWriteCheck") == 0);
    CHECK_EQ(xb_exports[160].conv, XB_FAST);
    CHECK_EQ(xb_exports[166].conv, XB_STD);
    CHECK_EQ(xb_exports[166].arg_bytes, 20);
    CHECK_EQ(xb_exports[8].conv, XB_CDECL);
    CHECK_EQ(xb_exports[156].conv, XB_DATA);
    CHECK(rl_xbox_export_name(367) == NULL);
    CHECK(rl_xbox_export_name(379) == NULL);
    CHECK_EQ(rl_xbox_export_addr(165), RL_XBOX_KSTUBS + 165u * RL_XBOX_KSTUB_SIZE);
    CHECK_EQ(rl_xbox_export_addr(0), 0);
}

TEST(thunks_bind_functions_to_stubs_and_variables_to_the_data_page)
{
    rl_ctx *c = boot();
    CHECK(c);
    const uint32_t table = 0x00011000u;
    rl_st32(mem, table, 0x80000000u | 165u);
    rl_st32(mem, table + 4u, 0x80000000u | 156u);
    rl_st32(mem, table + 8u, 0x80000000u | 322u);
    rl_st32(mem, table + 12u, 0);
    CHECK_EQ(rl_xbox_bind_thunks(m, table), 3);
    CHECK_EQ(rl_ld32(mem, table), RL_XBOX_KSTUBS + 165u * RL_XBOX_KSTUB_SIZE);
    CHECK_EQ(rl_ld32(mem, table + 4u), RL_XBOX_KDATA + XB_KD_TICK);
    CHECK_EQ(rl_ld32(mem, table + 8u), RL_XBOX_KDATA + XB_KD_HWINFO);
    uint32_t ver = rl_xbox_export_addr(324);
    CHECK_EQ(rl_ld16(mem, ver), 1);
    CHECK_EQ(rl_ld16(mem, ver + 4u), 5838);
    uint32_t serial = rl_xbox_export_addr(42);
    CHECK_EQ(rl_ld16(mem, serial), 16);
    CHECK(memcmp(mem + rl_ld32(mem, serial + 4u), "RELIFT", 6) == 0);
    CHECK(rl_xbox_export_served(156));
    CHECK(rl_xbox_export_served(165));
    CHECK(!rl_xbox_export_served(190));
    rl_st32(mem, table, 0x80000000u | 400u);
    CHECK_EQ(rl_xbox_bind_thunks(m, table), -1);
    CHECK(strstr(rl_xbox_last_stop(m), "ordinal 400") != NULL);
    rl_xbox_destroy(m);
}

TEST(the_kernel_unit_registers_a_stub_per_function)
{
    const rl_unit *u = rl_xbox_kernel_unit();
    CHECK(u->fn_count > 300);
    for (uint32_t i = 1; i < u->fn_count; i++)
        CHECK(u->fns[i - 1].guest_addr < u->fns[i].guest_addr);
    CHECK_EQ(u->fns[0].guest_addr, RL_XBOX_KSTUBS + 1u * RL_XBOX_KSTUB_SIZE);
}

TEST(a_stdcall_export_reads_the_stack_and_pops_its_arguments)
{
    rl_ctx *c = boot();
    CHECK(c);
    const uint32_t args[] = {0x3000, 0, 0x01FFFFFFu, 0x10000, XB_PAGE_READWRITE};
    CHECK_EQ(call(c, 166, args, 5), RET);
    CHECK_EQ(c->r[4], STACK);
    uint32_t va = c->r[0];
    CHECK(va >= RL_XBOX_RAM_MIRROR);
    CHECK_EQ(va & 0xFFFFu, 0);
    CHECK((va & RL_XBOX_PHYS_MASK) + 0x3000u <= 0x02000000u);
    const uint32_t q[] = {va};
    CHECK_EQ(call(c, 173, q, 1), RET);
    CHECK_EQ(c->r[0], va & RL_XBOX_PHYS_MASK);
    CHECK_EQ(call(c, 180, q, 1), RET);
    CHECK_EQ(c->r[0], 0x3000);
    rl_st32(mem, va, 0x11223344u);
    CHECK_EQ(rl_ld32(mem, va & RL_XBOX_PHYS_MASK), 0x11223344u);
    CHECK_EQ(call(c, 171, q, 1), RET);
    CHECK_EQ(call(c, 180, q, 1), RET);
    CHECK_EQ(c->r[0], 0);
    rl_xbox_destroy(m);
}

TEST(contiguous_allocations_respect_alignment_and_range)
{
    rl_ctx *c = boot();
    CHECK(c);
    const uint32_t aligns[] = {0, 0x1000, 0x4000, 0x100000};
    for (size_t i = 0; i < 4; i++) {
        const uint32_t a[] = {0x1800, 0x00100000u, 0x00FFFFFFu, aligns[i], XB_PAGE_READWRITE};
        CHECK_EQ(call(c, 166, a, 5), RET);
        uint32_t pa = c->r[0] & RL_XBOX_PHYS_MASK;
        CHECK(c->r[0] != 0);
        CHECK_EQ(pa & ((aligns[i] ? aligns[i] : XB_PAGE) - 1u), 0);
        CHECK(pa >= 0x00100000u && pa + 0x1800u <= 0x01000000u);
        CHECK_EQ(mem[c->r[0] + 0x17FF], 0);
    }
    const uint32_t big[] = {0x05000000u};
    CHECK_EQ(call(c, 165, big, 1), RET);
    CHECK_EQ(c->r[0], 0);
    const uint32_t s[] = {0x2000, XB_PAGE_READWRITE};
    CHECK_EQ(call(c, 167, s, 2), RET);
    uint32_t sys = c->r[0];
    CHECK(sys >= RL_XBOX_RAM_MIRROR);
    const uint32_t f[] = {sys};
    CHECK_EQ(call(c, 172, f, 1), RET);
    CHECK_EQ(c->r[0], 2);
    const uint32_t persist[] = {sys, 0x2000, 1};
    CHECK_EQ(call(c, 178, persist, 3), RET);
    CHECK_EQ(m->persist[xb_page_of(sys)], 1);
    rl_xbox_destroy(m);
}

TEST(nt_virtual_memory_allocates_queries_and_frees)
{
    rl_ctx *c = boot();
    CHECK(c);
    rl_st32(mem, BUF, 0);
    rl_st32(mem, BUF + 4u, 0x5000);
    const uint32_t a[] = {BUF, 0, BUF + 4u, XB_MEM_COMMIT | XB_MEM_RESERVE, XB_PAGE_READWRITE};
    CHECK_EQ(call(c, 184, a, 5), RET);
    CHECK_EQ(c->r[0], XB_STATUS_SUCCESS);
    uint32_t base = rl_ld32(mem, BUF);
    CHECK(base != 0 && base < RL_XBOX_RAM_SIZE);
    CHECK_EQ(base & 0xFFFFu, 0);
    CHECK_EQ(rl_ld32(mem, BUF + 4u), 0x5000);
    const uint32_t q[] = {base + 0x1234u, BUF + 0x100u};
    CHECK_EQ(call(c, 217, q, 2), RET);
    CHECK_EQ(c->r[0], XB_STATUS_SUCCESS);
    CHECK_EQ(rl_ld32(mem, BUF + 0x100u), base + 0x1000u);
    CHECK_EQ(rl_ld32(mem, BUF + 0x104u), base);
    CHECK_EQ(rl_ld32(mem, BUF + 0x10Cu), 0x4000);
    CHECK_EQ(rl_ld32(mem, BUF + 0x110u), XB_MEM_COMMIT);
    CHECK_EQ(rl_ld32(mem, BUF + 0x118u), XB_MEM_PRIVATE);
    rl_st32(mem, BUF + 4u, 0);
    const uint32_t f[] = {BUF, BUF + 4u, XB_MEM_RELEASE};
    CHECK_EQ(call(c, 199, f, 3), RET);
    CHECK_EQ(c->r[0], XB_STATUS_SUCCESS);
    CHECK_EQ(rl_ld32(mem, BUF + 4u), 0x5000);
    CHECK_EQ(call(c, 217, q, 2), RET);
    CHECK_EQ(rl_ld32(mem, BUF + 0x110u), XB_MEM_FREE);
    rl_xbox_destroy(m);
}

TEST(rtl_strings_init_copy_compare_and_convert)
{
    rl_ctx *c = boot();
    CHECK(c);
    const uint32_t s1 = BUF, s2 = BUF + 8u, u1 = BUF + 16u, t1 = BUF + 0x100u, t2 = BUF + 0x200u, d = BUF + 0x300u;
    put_str(t1, "Hello Xbox");
    put_str(t2, "HELLO XBOX");
    const uint32_t i1[] = {s1, t1}, i2[] = {s2, t2};
    CHECK_EQ(call(c, 289, i1, 2), RET);
    CHECK_EQ(rl_ld16(mem, s1), 10);
    CHECK_EQ(rl_ld16(mem, s1 + 2u), 11);
    CHECK_EQ(rl_ld32(mem, s1 + 4u), t1);
    CHECK_EQ(call(c, 289, i2, 2), RET);
    const uint32_t eq_cs[] = {s1, s2, 0}, eq_ci[] = {s1, s2, 1};
    CHECK_EQ(call(c, 279, eq_cs, 3), RET);
    CHECK_EQ(c->r[0] & 0xFF, 0);
    CHECK_EQ(call(c, 279, eq_ci, 3), RET);
    CHECK_EQ(c->r[0] & 0xFF, 1);
    CHECK_EQ(call(c, 270, eq_cs, 3), RET);
    CHECK((int32_t)c->r[0] > 0);
    rl_st16(mem, u1, 0);
    rl_st16(mem, u1 + 2u, 64);
    rl_st32(mem, u1 + 4u, d);
    const uint32_t conv[] = {u1, s1, 0};
    CHECK_EQ(call(c, 260, conv, 3), RET);
    CHECK_EQ(c->r[0], XB_STATUS_SUCCESS);
    CHECK_EQ(rl_ld16(mem, u1), 20);
    CHECK_EQ(rl_ld16(mem, d + 2u), 'e');
    CHECK_EQ(rl_ld16(mem, d + 20u), 0);
    rl_st16(mem, s2, 0);
    rl_st16(mem, s2 + 2u, 4);
    rl_st32(mem, s2 + 4u, BUF + 0x400u);
    const uint32_t cp[] = {s2, s1};
    CHECK_EQ(call(c, 272, cp, 2), RET);
    CHECK_EQ(rl_ld16(mem, s2), 4);
    CHECK(memcmp(mem + BUF + 0x400u, "Hell", 4) == 0);
    const uint32_t ui[] = {BUF + 0x500u, BUF + 0x200u};
    rl_st16(mem, BUF + 0x200u, 'A');
    rl_st16(mem, BUF + 0x202u, 0);
    CHECK_EQ(call(c, 290, ui, 2), RET);
    CHECK_EQ(rl_ld16(mem, BUF + 0x500u), 2);
    CHECK_EQ(rl_ld16(mem, BUF + 0x502u), 4);
    put_str(t1, "  -0x1f");
    const uint32_t ci[] = {t1, 0, BUF + 0x600u};
    CHECK_EQ(call(c, 267, ci, 3), RET);
    CHECK_EQ(rl_ld32(mem, BUF + 0x600u), (uint32_t)-31);
    const uint32_t ic[] = {255, 16, 8, BUF + 0x700u};
    CHECK_EQ(call(c, 292, ic, 4), RET);
    CHECK(strcmp((const char *)mem + BUF + 0x700u, "FF") == 0);
    rl_xbox_destroy(m);
}

TEST(rtl_memory_fills_compares_and_moves)
{
    rl_ctx *c = boot();
    CHECK(c);
    const uint32_t fill[] = {BUF, 16, 0xAB};
    CHECK_EQ(call(c, 284, fill, 3), RET);
    CHECK_EQ(mem[BUF + 15u], 0xAB);
    CHECK_EQ(mem[BUF + 16u], 0);
    const uint32_t fu[] = {BUF + 0x40u, 12, 0xDEADBEEFu};
    CHECK_EQ(call(c, 285, fu, 3), RET);
    CHECK_EQ(rl_ld32(mem, BUF + 0x48u), 0xDEADBEEFu);
    const uint32_t cu[] = {BUF + 0x40u, 16, 0xDEADBEEFu};
    CHECK_EQ(call(c, 269, cu, 3), RET);
    CHECK_EQ(c->r[0], 12);
    const uint32_t mv[] = {BUF + 4u, BUF, 8};
    CHECK_EQ(call(c, 298, mv, 3), RET);
    const uint32_t cm[] = {BUF, BUF + 4u, 16};
    CHECK_EQ(call(c, 268, cm, 3), RET);
    CHECK_EQ(c->r[0], 12);
    const uint32_t z[] = {BUF, 8};
    CHECK_EQ(call(c, 320, z, 2), RET);
    CHECK_EQ(rl_ld32(mem, BUF + 4u), 0);
    rl_xbox_destroy(m);
}

TEST(a_fastcall_export_reads_ecx_and_edx)
{
    rl_ctx *c = boot();
    CHECK(c);
    c->r[1] = 0x12345678u;
    CHECK_EQ(call(c, 307, NULL, 0), RET);
    CHECK_EQ(c->r[0], 0x78563412u);
    CHECK_EQ(c->r[4], STACK);
    c->r[1] = 2;
    CHECK_EQ(call(c, 160, NULL, 0), RET);
    CHECK_EQ(c->r[0], 0);
    CHECK_EQ(m->irql, 2);
    c->r[1] = 0;
    CHECK_EQ(call(c, 161, NULL, 0), RET);
    CHECK_EQ(m->irql, 0);
    rl_st32(mem, BUF, 5);
    c->r[1] = BUF;
    c->r[2] = 9;
    const uint32_t cmp[] = {5};
    CHECK_EQ(call(c, 51, cmp, 1), RET);
    CHECK_EQ(c->r[0], 5);
    CHECK_EQ(rl_ld32(mem, BUF), 9);
    CHECK_EQ(c->r[4], STACK);
    rl_xbox_destroy(m);
}

TEST(critical_sections_recurse_on_one_thread)
{
    rl_ctx *c = boot();
    CHECK(c);
    const uint32_t cs[] = {BUF};
    CHECK_EQ(call(c, 291, cs, 1), RET);
    CHECK_EQ(rl_ld32(mem, BUF + 16u), (uint32_t)-1);
    CHECK_EQ(call(c, 277, cs, 1), RET);
    CHECK_EQ(call(c, 277, cs, 1), RET);
    CHECK_EQ(rl_ld32(mem, BUF + 20u), 2);
    CHECK_EQ(call(c, 294, cs, 1), RET);
    CHECK_EQ(call(c, 294, cs, 1), RET);
    CHECK_EQ(rl_ld32(mem, BUF + 24u), 0);
    CHECK_EQ(rl_ld32(mem, BUF + 16u), (uint32_t)-1);
    CHECK_EQ(call(c, 306, cs, 1), RET);
    CHECK_EQ(c->r[0], 1);
    rl_xbox_destroy(m);
}

TEST(ke_time_counts_at_3375000_hz)
{
    rl_ctx *c = boot();
    CHECK(c);
    CHECK_EQ(call(c, 127, NULL, 0), RET);
    CHECK_EQ(c->r[0], 3375000u);
    CHECK_EQ(c->r[2], 0);
    CHECK_EQ(call(c, 126, NULL, 0), RET);
    uint64_t a = c->r[0] | (uint64_t)c->r[2] << 32;
    const uint32_t us[] = {2000};
    CHECK_EQ(call(c, 151, us, 1), RET);
    CHECK_EQ(call(c, 126, NULL, 0), RET);
    uint64_t b = c->r[0] | (uint64_t)c->r[2] << 32;
    CHECK(b - a >= 6750u);
    const uint32_t st[] = {BUF};
    CHECK_EQ(call(c, 128, st, 1), RET);
    uint64_t t = rl_ld32(mem, BUF) | (uint64_t)rl_ld32(mem, BUF + 4u) << 32;
    CHECK(t > 130000000000000000ull);
    CHECK_EQ(rl_ld32(mem, rl_xbox_export_addr(157)), 10000);
    rl_xbox_destroy(m);
}

TEST(dbg_print_formats_from_the_guest_stack)
{
    rl_ctx *c = boot();
    CHECK(c);
    put_str(BUF, "hi %s %d %04x %c %%\n");
    put_str(BUF + 0x100u, "xbox");
    const uint32_t a[] = {BUF, BUF + 0x100u, (uint32_t)-7, 0xBEEF, 'z'};
    CHECK_EQ(call(c, 8, a, 5), RET);
    CHECK_EQ(c->r[4], STACK - 4u * 5u - 4u + 4u);
    CHECK(strcmp(sink_text, "hi xbox -7 beef z %\n") == 0);
    const uint32_t sp[] = {BUF + 0x200u, BUF + 0x300u, 42};
    put_str(BUF + 0x300u, "n=%u");
    CHECK_EQ(call(c, 362, sp, 3), RET);
    CHECK_EQ(c->r[0], 4);
    CHECK(strcmp((const char *)mem + BUF + 0x200u, "n=42") == 0);
    rl_xbox_destroy(m);
}

TEST(smbus_reads_the_smc_and_eeprom_model)
{
    rl_ctx *c = boot();
    CHECK(c);
    char ver[4] = {0};
    for (int i = 0; i < 3; i++) {
        const uint32_t r[] = {0x20, 0x01, 0, BUF};
        CHECK_EQ(call(c, 45, r, 4), RET);
        CHECK_EQ(c->r[0], XB_STATUS_SUCCESS);
        ver[i] = (char)rl_ld32(mem, BUF);
    }
    CHECK(strcmp(ver, "P01") == 0);
    const uint32_t av[] = {0x20, 0x04, 0, BUF};
    CHECK_EQ(call(c, 45, av, 4), RET);
    CHECK_EQ(rl_ld32(mem, BUF), 1);
    const uint32_t w[] = {0xA8, 0x10, 1, 0xBEEF};
    CHECK_EQ(call(c, 50, w, 4), RET);
    CHECK_EQ(c->r[0], XB_STATUS_SUCCESS);
    const uint32_t r[] = {0xA9, 0x10, 1, BUF};
    CHECK_EQ(call(c, 45, r, 4), RET);
    CHECK_EQ(rl_ld32(mem, BUF), 0xBEEF);
    const uint32_t none[] = {0x22, 0, 0, BUF};
    CHECK_EQ(call(c, 45, none, 4), RET);
    CHECK_EQ(c->r[0], XB_STATUS_UNSUCCESSFUL);
    rl_xbox_destroy(m);
}

TEST(av_saved_data_round_trips)
{
    rl_ctx *c = boot();
    CHECK(c);
    const uint32_t s[] = {0x80F00000u};
    CHECK_EQ(call(c, 4, s, 1), RET);
    CHECK_EQ(call(c, 1, NULL, 0), RET);
    CHECK_EQ(c->r[0], 0x80F00000u);
    const uint32_t o[] = {RL_XBOX_NV2A, 6, 0, BUF};
    CHECK_EQ(call(c, 2, o, 4), RET);
    CHECK(rl_ld32(mem, BUF) != 0);
    rl_xbox_destroy(m);
}

TEST(hal_return_to_firmware_ends_the_process)
{
    rl_ctx *c = boot();
    CHECK(c);
    const uint32_t r[] = {2};
    CHECK_EQ(call(c, 49, r, 1), RL_PENDING);
    CHECK_EQ(rl_common(c)->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK_EQ(rl_common(c)->pend.code, 0);
    rl_xbox_destroy(m);
}

TEST(an_unimplemented_ordinal_stops_with_its_name)
{
    rl_ctx *c = boot();
    CHECK(c);
    const uint32_t a[] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    CHECK_EQ(call(c, 190, a, 11), RL_PENDING);
    CHECK_EQ(rl_common(c)->pend.kind, RL_PEND_EXIT_PROCESS);
    CHECK_EQ(rl_common(c)->pend.code, RL_EXIT_SOFTWARE);
    CHECK(strstr(rl_xbox_last_stop(m), "190") != NULL);
    CHECK(strstr(rl_xbox_last_stop(m), "NtCreateFile") != NULL);
    CHECK(strstr(rl_xbox_last_stop(m), "not implemented") != NULL);
    CHECK_EQ(call(c, 999, NULL, 0), RL_PENDING);
    CHECK(strstr(rl_xbox_last_stop(m), "999") != NULL);
    rl_xbox_destroy(m);
}
#define G_PING 0x00030000u
#define G_PONG 0x00030010u
#define G_DPC 0x00030020u
#define G_CS 0x00030030u
#define G_EXIT 0x00030040u
#define G_HIGH 0x00030050u
#define KRET 0x00031000u
#define EV_A 0x00200000u
#define EV_B 0x00200020u
#define SEM 0x00200040u
#define MUT 0x00200060u
#define TIMER 0x00200080u
#define DPC 0x002000C0u
#define CS 0x00200100u
#define LOG 0x00201000u
#define OUT 0x00202000u
#define ROUNDS 5u

static uint32_t log_n;

static void note(uint32_t v) { rl_st32(mem, LOG + 4u * log_n++, v); }

static uint32_t kc(rl_ctx *c, uint32_t ordinal, const uint32_t *args, unsigned n)
{
    for (unsigned i = n; i-- > 0;) {
        c->r[4] -= 4u;
        rl_st32(mem, c->r[4], args[i]);
    }
    c->r[4] -= 4u;
    rl_st32(mem, c->r[4], KRET);
    uint64_t r = rl_xbox_kcall(c, mem, ordinal);
    if (r != KRET)
        rl_stop("test", "kernel call %u returned 0x%llx: %s", ordinal, (unsigned long long)r, rl_xbox_last_stop(m));
    return c->r[0];
}

static uint32_t wait1(rl_ctx *c, uint32_t obj)
{
    const uint32_t a[] = {obj, 0, 0, 0, 0};
    return kc(c, 159, a, 5);
}

static void set_event(rl_ctx *c, uint32_t ev)
{
    const uint32_t a[] = {ev, 1, 0};
    kc(c, 145, a, 3);
}

static uint64_t g_pong(rl_ctx *c, uint8_t *mem_)
{
    uint32_t ctx = rl_ld32(mem_, c->r[4] + 4u);
    for (uint32_t i = 0; i < ROUNDS; i++) {
        wait1(c, EV_A);
        note(0x200u + i + ctx);
        set_event(c, EV_B);
    }
    return tg_i386_return(c, mem_, 4);
}

static uint64_t g_ping(rl_ctx *c, uint8_t *mem_)
{
    (void)mem_;
    return tg_i386_return(c, mem_, 4);
}

static uint64_t g_dpc(rl_ctx *c, uint8_t *mem_)
{
    uint32_t d = rl_ld32(mem_, c->r[4] + 4u), ctx = rl_ld32(mem_, c->r[4] + 8u);
    note(d == DPC ? 0xD00u + ctx : 0xBADu);
    note(kc(c, 103, NULL, 0));
    return tg_i386_return(c, mem_, 16);
}

static uint64_t g_cs(rl_ctx *c, uint8_t *mem_)
{
    const uint32_t a[] = {CS};
    note(0xC10u);
    kc(c, 277, a, 1);
    note(0xC11u);
    kc(c, 294, a, 1);
    return tg_i386_return(c, mem_, 4);
}

static uint64_t g_exit(rl_ctx *c, uint8_t *mem_)
{
    (void)mem_;
    note(0xE0u);
    const uint32_t a[] = {0x1234u};
    kc(c, 258, a, 1);
    note(0xE1u);
    return RL_PENDING;
}

static uint64_t g_high(rl_ctx *c, uint8_t *mem_)
{
    note(0x400u);
    const uint32_t pr[] = {kc(c, 104, NULL, 0), 20};
    kc(c, 148, pr, 2);
    wait1(c, SEM);
    note(0x401u);
    return tg_i386_return(c, mem_, 4);
}

static const rl_fn_entry thread_fns[] = {
    {G_PING, 16, 0, g_ping}, {G_PONG, 16, 0, g_pong}, {G_DPC, 16, 0, g_dpc},
    {G_CS, 16, 0, g_cs},     {G_EXIT, 16, 0, g_exit}, {G_HIGH, 16, 0, g_high},
};

static rl_ctx *boot_threads(void)
{
    if (rl_core_init(rl_xbox_guest(), rl_x86_cpu()) != 0)
        return NULL;
    rl_units_reset();
    static rl_unit unit;
    unit = (rl_unit){.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 6, .fns = thread_fns,
                     .name = "xbox threads test"};
    const rl_unit *units[] = {&unit};
    if (rl_units_register(units, 1) != 0)
        return NULL;
    log_n = 0;
    rl_ctx *c = boot();
    if (c)
        c->r[4] = STACK;
    return c;
}

static uint32_t create_thread(rl_ctx *c, uint32_t start, uint32_t context)
{
    const uint32_t a[] = {OUT, 0, 0, 0, OUT + 4u, start, context, 0, 0, 0};
    return kc(c, 255, a, 10) == 0 ? rl_ld32(mem, OUT) : 0;
}

static uint64_t g_finish_after_entry(rl_ctx *c, uint8_t *mem_)
{
    const uint32_t primary = rl_ld32(mem_, c->r[4] + 4u);
    if (wait1(c, primary) != 0)
        rl_stop("test", "the entry thread did not signal its termination");
    fputs("worker finished\n", stderr);
    c->r[4] -= 8u;
    rl_st32(mem_, c->r[4], KRET);
    rl_st32(mem_, c->r[4] + 4, 2);
    return rl_xbox_kcall(c, mem_, 49);
}

static uint64_t g_entry_starts_worker(rl_ctx *c, uint8_t *mem_)
{
    mem = mem_;
    if (!create_thread(c, G_PONG, kc(c, 104, NULL, 0)))
        rl_stop("test", "the entry did not create its worker");
    return tg_i386_return(c, mem_, 0);
}

static int entry_returns(const char *arg)
{
    (void)arg;
    static const uint8_t image[32];
    static const rl_fn_entry fns[] = {
        {G_PING, 16, 0, g_entry_starts_worker}, {G_PONG, 16, 0, g_finish_after_entry},
    };
    static const rl_unit unit = {.abi_version = RL_ABI_VERSION, .ctx_size = sizeof(rl_ctx), .fn_count = 2,
                                 .fns = fns, .name = "xbox returning entry test"};
    const rl_xbox_program program = {.unit = &unit, .image = image, .base = G_PING, .size = sizeof image,
                                     .entry = G_PING, .code_hi = G_PONG + 16};
    return rl_xbox_main(&program, 0, NULL);
}

TEST(returning_title_entry_leaves_its_worker_running)
{
    char error[4096];
    const int status = t_child(entry_returns, "", error, sizeof error);
    T_CHECK_CHILD(status, error);
    CHECK(strstr(error, "worker finished\n") != NULL);
}

TEST(two_threads_ping_pong_through_events)
{
    rl_ctx *c = boot_threads();
    CHECK(c);
    const uint32_t ea[] = {EV_A, 1, 0}, eb[] = {EV_B, 1, 0};
    kc(c, 108, ea, 3);
    kc(c, 108, eb, 3);
    CHECK_EQ(rl_ld8(mem, EV_A), 1);
    uint32_t h = create_thread(c, G_PONG, 0x10u);
    CHECK(h != 0);
    for (uint32_t i = 0; i < ROUNDS; i++) {
        note(0x100u + i);
        set_event(c, EV_A);
        CHECK_EQ(wait1(c, EV_B), 0);
    }
    CHECK_EQ(log_n, 2u * ROUNDS);
    for (uint32_t i = 0; i < ROUNDS; i++) {
        CHECK_EQ(rl_ld32(mem, LOG + 8u * i), 0x100u + i);
        CHECK_EQ(rl_ld32(mem, LOG + 8u * i + 4u), 0x210u + i);
    }
    const uint32_t ref[] = {h, 0, OUT + 8u};
    CHECK_EQ(kc(c, 246, ref, 3), 0);
    uint32_t kt = rl_ld32(mem, OUT + 8u);
    CHECK_EQ(rl_ld8(mem, kt), 6);
    const uint32_t hw[] = {h, 0, 0};
    CHECK_EQ(kc(c, 233, hw, 3), 0);
    CHECK_EQ(rl_ld32(mem, kt + 4u), 1);
    const uint32_t cl[] = {h};
    CHECK_EQ(kc(c, 187, cl, 1), 0);
    CHECK_EQ(kc(c, 187, cl, 1), 0xC0000008u);
    c->r[1] = kt;
    kc(c, 250, NULL, 0);
    rl_xbox_destroy(m);
}

TEST(waits_time_out_on_the_virtual_clock)
{
    rl_ctx *c = boot_threads();
    CHECK(c);
    const uint32_t ea[] = {EV_A, 0, 0};
    kc(c, 108, ea, 3);
    rl_st32(mem, OUT, (uint32_t)-500000);
    rl_st32(mem, OUT + 4u, 0xFFFFFFFFu);
    const uint32_t w[] = {EV_A, 0, 0, 0, OUT};
    uint32_t t0 = rl_ld32(mem, rl_xbox_export_addr(156));
    CHECK_EQ(kc(c, 159, w, 5), 0x102u);
    uint32_t t1 = rl_ld32(mem, rl_xbox_export_addr(156));
    CHECK(t1 - t0 >= 50u && t1 - t0 <= 51u);
    rl_st32(mem, OUT, 0);
    rl_st32(mem, OUT + 4u, 0);
    CHECK_EQ(kc(c, 159, w, 5), 0x102u);
    rl_st32(mem, OUT, (uint32_t)-10000000);
    rl_st32(mem, OUT + 4u, 0xFFFFFFFFu);
    const uint32_t d[] = {0, 0, OUT};
    CHECK_EQ(kc(c, 99, d, 3), 0);
    CHECK(rl_ld32(mem, rl_xbox_export_addr(156)) - t1 >= 1000u);
    rl_xbox_destroy(m);
}

TEST(semaphores_and_multiple_waits)
{
    rl_ctx *c = boot_threads();
    CHECK(c);
    const uint32_t si[] = {SEM, 2, 3}, ei[] = {EV_A, 0, 0};
    kc(c, 112, si, 3);
    kc(c, 108, ei, 3);
    CHECK_EQ(wait1(c, SEM), 0);
    CHECK_EQ(wait1(c, SEM), 0);
    CHECK_EQ(rl_ld32(mem, SEM + 4u), 0);
    rl_st32(mem, OUT + 0x10u, EV_A);
    rl_st32(mem, OUT + 0x14u, SEM);
    rl_st32(mem, OUT, 0);
    rl_st32(mem, OUT + 4u, 0);
    const uint32_t any[] = {2, OUT + 0x10u, 1, 0, 0, 0, OUT, 0};
    CHECK_EQ(kc(c, 158, any, 8), 0x102u);
    const uint32_t rel[] = {SEM, 0, 1, 0};
    CHECK_EQ(kc(c, 132, rel, 4), 0);
    CHECK_EQ(kc(c, 158, any, 8), 1);
    set_event(c, EV_A);
    kc(c, 132, rel, 4);
    const uint32_t all[] = {2, OUT + 0x10u, 0, 0, 0, 0, OUT, 0};
    CHECK_EQ(kc(c, 158, all, 8), 0);
    CHECK_EQ(rl_ld32(mem, EV_A + 4u), 1);
    CHECK_EQ(rl_ld32(mem, SEM + 4u), 0);
    rl_xbox_destroy(m);
}

TEST(a_higher_priority_thread_preempts_at_the_signal)
{
    rl_ctx *c = boot_threads();
    CHECK(c);
    const uint32_t si[] = {SEM, 0, 1};
    kc(c, 112, si, 3);
    create_thread(c, G_HIGH, 0);
    CHECK_EQ(log_n, 0);
    rl_st32(mem, OUT + 0x20u, 0);
    rl_st32(mem, OUT + 0x24u, 0);
    const uint32_t y[] = {0, 0, OUT + 0x20u};
    CHECK_EQ(kc(c, 99, y, 3), 0);
    CHECK_EQ(log_n, 1);
    note(0x300u);
    const uint32_t rel[] = {SEM, 0, 1, 0};
    kc(c, 132, rel, 4);
    CHECK_EQ(log_n, 3);
    CHECK_EQ(rl_ld32(mem, LOG + 8u), 0x401u);
    rl_xbox_destroy(m);
}

TEST(mutants_recurse_and_hand_over)
{
    rl_ctx *c = boot_threads();
    CHECK(c);
    const uint32_t mi[] = {MUT, 0};
    kc(c, 110, mi, 2);
    CHECK_EQ(wait1(c, MUT), 0);
    CHECK_EQ(wait1(c, MUT), 0);
    CHECK_EQ((int32_t)rl_ld32(mem, MUT + 4u), -1);
    CHECK_EQ(rl_ld32(mem, MUT + 0x18u), kc(c, 104, NULL, 0));
    const uint32_t rel[] = {MUT, 0, 0, 0};
    CHECK_EQ(kc(c, 131, rel, 4), (uint32_t)-1);
    CHECK_EQ(kc(c, 131, rel, 4), 0);
    CHECK_EQ(rl_ld32(mem, MUT + 4u), 1);
    CHECK_EQ(rl_ld32(mem, MUT + 0x18u), 0);
    rl_xbox_destroy(m);
}

TEST(timers_signal_and_queue_their_dpc)
{
    rl_ctx *c = boot_threads();
    CHECK(c);
    const uint32_t ti[] = {TIMER, 0}, di[] = {DPC, G_DPC, 7};
    kc(c, 113, ti, 2);
    kc(c, 107, di, 3);
    const uint32_t st[] = {TIMER, (uint32_t)-200000, 0xFFFFFFFFu, 0, DPC};
    CHECK_EQ(kc(c, 150, st, 5), 0);
    CHECK_EQ(log_n, 0);
    CHECK_EQ(wait1(c, TIMER), 0);
    CHECK_EQ(log_n, 2);
    CHECK_EQ(rl_ld32(mem, LOG), 0xD07u);
    CHECK_EQ(rl_ld32(mem, LOG + 4u), 2);
    CHECK_EQ(rl_ld32(mem, TIMER + 4u), 1);
    CHECK_EQ(wait1(c, TIMER), 0);
    const uint32_t q[] = {DPC, 1, 2};
    CHECK_EQ(kc(c, 119, q, 3), 1);
    CHECK_EQ(log_n, 4);
    const uint32_t cancel[] = {TIMER};
    CHECK_EQ(kc(c, 97, cancel, 1), 0);
    rl_xbox_destroy(m);
}

TEST(nt_objects_through_handles)
{
    rl_ctx *c = boot_threads();
    CHECK(c);
    const uint32_t ce[] = {OUT, 0, 1, 0}, cs[] = {OUT + 4u, 0, 1, 2}, cm[] = {OUT + 8u, 0, 1};
    CHECK_EQ(kc(c, 189, ce, 4), 0);
    CHECK_EQ(kc(c, 193, cs, 4), 0);
    CHECK_EQ(kc(c, 192, cm, 3), 0);
    uint32_t he = rl_ld32(mem, OUT), hs = rl_ld32(mem, OUT + 4u), hm = rl_ld32(mem, OUT + 8u);
    CHECK(he && hs && hm && he != hs);
    rl_st32(mem, OUT + 0x20u, 0);
    rl_st32(mem, OUT + 0x24u, 0);
    const uint32_t we[] = {he, 0, OUT + 0x20u};
    CHECK_EQ(kc(c, 233, we, 3), 0x102u);
    const uint32_t se[] = {he, OUT + 0x30u};
    CHECK_EQ(kc(c, 225, se, 2), 0);
    CHECK_EQ(rl_ld32(mem, OUT + 0x30u), 0);
    CHECK_EQ(kc(c, 233, we, 3), 0);
    CHECK_EQ(kc(c, 233, we, 3), 0x102u);
    rl_st32(mem, OUT + 0x40u, hs);
    rl_st32(mem, OUT + 0x44u, hm);
    const uint32_t wm[] = {2, OUT + 0x40u, 0, 0, 0, OUT + 0x20u};
    CHECK_EQ(kc(c, 235, wm, 6), 0);
    const uint32_t rs[] = {hs, 5, OUT + 0x30u};
    CHECK_EQ(kc(c, 222, rs, 3), 0xC0000047u);
    const uint32_t rm[] = {hm, OUT + 0x30u};
    CHECK_EQ(kc(c, 221, rm, 2), 0);
    CHECK_EQ(kc(c, 221, rm, 2), 0);
    CHECK_EQ(kc(c, 221, rm, 2), 0xC0000046u);
    const uint32_t ref[] = {he, rl_xbox_export_addr(16), OUT + 0x50u};
    CHECK_EQ(kc(c, 246, ref, 3), 0);
    uint32_t ev = rl_ld32(mem, OUT + 0x50u);
    CHECK_EQ(rl_ld8(mem, ev), 1);
    const uint32_t bad[] = {he, rl_xbox_export_addr(30), OUT + 0x50u};
    CHECK_EQ(kc(c, 246, bad, 3), 0xC0000024u);
    const uint32_t cl[] = {he};
    CHECK_EQ(kc(c, 187, cl, 1), 0);
    CHECK_EQ(kc(c, 233, we, 3), 0xC0000008u);
    c->r[1] = ev;
    kc(c, 250, NULL, 0);
    rl_xbox_destroy(m);
}

TEST(critical_sections_wait_for_their_owner)
{
    rl_ctx *c = boot_threads();
    CHECK(c);
    const uint32_t a[] = {CS};
    kc(c, 291, a, 1);
    kc(c, 277, a, 1);
    uint32_t h = create_thread(c, G_CS, 0);
    rl_st32(mem, OUT + 0x20u, (uint32_t)-10000);
    rl_st32(mem, OUT + 0x24u, 0xFFFFFFFFu);
    const uint32_t d[] = {0, 0, OUT + 0x20u};
    kc(c, 99, d, 3);
    CHECK_EQ(log_n, 1);
    CHECK_EQ(rl_ld32(mem, CS + 16u), 1);
    note(0xC00u);
    kc(c, 294, a, 1);
    const uint32_t hw[] = {h, 0, 0};
    CHECK_EQ(kc(c, 233, hw, 3), 0);
    CHECK_EQ(log_n, 3);
    CHECK_EQ(rl_ld32(mem, LOG + 8u), 0xC11u);
    CHECK_EQ(rl_ld32(mem, CS + 16u), (uint32_t)-1);
    rl_xbox_destroy(m);
}

TEST(ps_terminate_system_thread_ends_the_thread)
{
    rl_ctx *c = boot_threads();
    CHECK(c);
    uint32_t h = create_thread(c, G_EXIT, 0);
    const uint32_t hw[] = {h, 0, 0};
    CHECK_EQ(kc(c, 233, hw, 3), 0);
    CHECK_EQ(log_n, 1);
    CHECK_EQ(rl_ld32(mem, LOG), 0xE0u);
    rl_xbox_destroy(m);
}
TEST(a_wait_no_thread_can_end_stops_with_a_deadlock_report)
{
    rl_ctx *c = boot_threads();
    CHECK(c);
    const uint32_t ea[] = {EV_A, 0, 0};
    kc(c, 108, ea, 3);
    c->r[4] = STACK;
    const uint32_t w[] = {EV_A, 0, 0, 0, 0};
    CHECK_EQ(call(c, 159, w, 5), RL_PENDING);
    CHECK(strstr(rl_xbox_last_stop(m), "deadlock") != NULL);
    CHECK(strstr(rl_xbox_last_stop(m), "KeWaitForSingleObject") != NULL);
    c->pend.kind = RL_PEND_NONE;
    rl_xbox_destroy(m);
}

static uint32_t cpuid(uint32_t leaf, unsigned reg) { return rl_x86_cpuid(leaf, 0, reg, 0xFFFFFFFFu, 0xFFFFFFFFu); }

TEST(cpuid_answers_as_the_consoles_pentium_iii)
{
    rl_ctx *c = boot();
    CHECK(c);
    CHECK_EQ(cpuid(0, 0), 2u);
    CHECK_EQ(cpuid(0, 1), 0x756e6547u);
    CHECK_EQ(cpuid(0, 3), 0x49656e69u);
    CHECK_EQ(cpuid(0, 2), 0x6c65746eu);
    CHECK_EQ(cpuid(1, 0), 0x0000068Au);
    CHECK_EQ(cpuid(1, 2), 0u);
    CHECK_EQ(cpuid(1, 3) & (1u << 25), 1u << 25);
    CHECK_EQ(cpuid(1, 3) & (1u << 26), 0u);
    CHECK_EQ(cpuid(1, 3) & (1u << 15), 1u << 15);
    CHECK_EQ(cpuid(2, 0), 0x03020101u);
    CHECK_EQ(cpuid(7, 3), cpuid(2, 3));
    CHECK_EQ(cpuid(0x80000000u, 0), 0x80000000u);
    CHECK_EQ(cpuid(0x80000001u, 3), 0x0C040841u);
    rl_xbox_destroy(m);
    CHECK_EQ(cpuid(1, 0) == 0x0000068Au && cpuid(0, 0) == 2u, 0);
}

TEST(ring0_instructions_reach_the_pci_smbus_msr_and_cr_models)
{
    rl_ctx *c = boot();
    CHECK(c);
    rl_x86_port_out(c, 0xCF8, 0x80000000u, 32);
    CHECK_EQ(rl_x86_port_in(c, 0xCFC, 32), 0x02A510DEu);
    rl_x86_port_out(c, 0xCF8, 0x80010000u, 32);
    CHECK_EQ(rl_x86_port_in(c, 0xCFC, 32), 0x02A010DEu);
    rl_x86_port_out(c, 0xCF8, 0x80000000u | (31u << 11), 32);
    CHECK_EQ(rl_x86_port_in(c, 0xCFC, 32), 0xFFFFFFFFu);
    rl_x86_port_out(c, 0x21, 0xFF, 8);
    rl_x86_port_out(c, 0xC004, (0x10u << 1) | 1u, 8);
    rl_x86_port_out(c, 0xC008, 0x04, 8);
    rl_x86_port_out(c, 0xC002, 0x0A, 8);
    CHECK_EQ(rl_x86_port_in(c, 0xC000, 8) & 0x10u, 0x10u);
    CHECK_EQ(rl_x86_port_in(c, 0xC006, 8), 1u);
    rl_x86_wrmsr(c, 0x200, 0x12345678abcdull);
    CHECK_EQ(rl_x86_rdmsr(c, 0x200), 0x12345678abcdull);
    rl_x86_sys(c, mem, RL_X86_SYS_WRITE_CR, 3, 0x0000F000u);
    CHECK_EQ(rl_x86_sys(c, mem, RL_X86_SYS_READ_CR, 3, 0), 0x0000F000u);
    CHECK_EQ(rl_x86_sys(c, mem, RL_X86_SYS_READ_CR, 0, 0) & 0x80000001u, 0x80000001u);
    rl_x86_sys(c, mem, RL_X86_SYS_WRITE_DT, 2, 0x8000F000u);
    CHECK_EQ(rl_x86_sys(c, mem, RL_X86_SYS_READ_DT, 2, 0), 0x8000F000u);
    CHECK_EQ(rl_x86_sys(c, mem, RL_X86_SYS_INVLPG, 0x1000, 0), 0u);
    CHECK_EQ(c->pend.kind, RL_PEND_NONE);
    rl_x86_port_in(c, 0x1F0, 8);
    CHECK(c->pend.kind != RL_PEND_NONE);
    c->pend.kind = RL_PEND_NONE;
    rl_xbox_destroy(m);
}

TEST(fs_points_at_a_kpcr_whose_prcb_names_the_thread)
{
    rl_ctx *c = boot();
    CHECK(c);
    uint32_t kt = xb_main_thread(m, 0x80100000u, 0x800F0000u, 0x80100010u);
    CHECK(kt != 0);
    uint32_t pcr = c->fs_base;
    CHECK_EQ(pcr, kt + XB_KPCR_OFF);
    CHECK_EQ(rl_ld32(mem, pcr + 0x18u), pcr);
    CHECK_EQ(rl_ld32(mem, pcr + 0x04u), 0x80100000u);
    CHECK_EQ(rl_ld32(mem, pcr + 0x28u), kt);
    CHECK_EQ(rl_ld32(mem, rl_ld32(mem, pcr + 0x28u) + 0x28u), 0x80100010u);
    CHECK_EQ(rl_x86_load_seg(c, 4, 0x28), pcr);
    rl_xbox_destroy(m);
}

TEST(the_whole_eeprom_reads_as_binary_with_the_video_standard)
{
    rl_ctx *c = boot();
    CHECK(c);
    const uint32_t type = BUF, out_len = BUF + 4u, value = BUF + 0x100u;
    const uint32_t args[] = {0xFFFF, type, value, 256, out_len};
    call(c, 24, args, 5);
    CHECK_EQ(c->r[0], 0u);
    CHECK_EQ(rl_ld32(mem, type), 3u);
    CHECK_EQ(rl_ld32(mem, out_len), 256u);
    CHECK_EQ(rl_ld32(mem, value + 0x58u), 0x00400100u);
    rl_xbox_destroy(m);
}

TEST(hal_pci_space_reads_the_nv2a_ids_and_its_window)
{
    rl_ctx *c = boot();
    CHECK(c);
    const uint32_t a[] = {1, 0, 0, BUF, 4, 0};
    call(c, 46, a, 6);
    CHECK_EQ(rl_ld32(mem, BUF), 0x02A010DEu);
    const uint32_t b[] = {1, 0, 0x10, BUF, 4, 0};
    call(c, 46, b, 6);
    CHECK_EQ(rl_ld32(mem, BUF), RL_XBOX_NV2A);
    rl_xbox_destroy(m);
}

static int unsupported_pci_write(const char *arg)
{
    (void)arg;
    rl_ctx *c = boot();
    if (!c)
        return 1;
    rl_st32(mem, BUF, 0x12345678u);
    const uint32_t write[] = {1, 0, 0x10, BUF, 4, 1};
    const uint32_t read[] = {1, 0, 0x10, BUF, 4, 0};
    uint64_t first = call(c, 46, write, 6), second = call(c, 46, write, 6);
    uint64_t read_ret = call(c, 46, read, 6);
    bool ok = first == RET && second == RET && read_ret == RET && rl_ld32(mem, BUF) == RL_XBOX_NV2A;
    rl_xbox_destroy(m);
    return ok ? 0 : 1;
}

TEST(hal_pci_space_reports_unmodeled_writes_once)
{
    char error[4096] = {0};
    int status = t_child(unsupported_pci_write, "", error, sizeof error);
    T_CHECK_CHILD(status, "PCI write fixture");
    const char *mark = "HalReadWritePCISpace write to bus 1 slot 0x0 register 0x10 (4 bytes) is not emulated";
    const char *line = strstr(error, mark);
    CHECK(line);
    CHECK(!strstr(line + strlen(mark), mark));
}

TEST(more_than_64_written_msrs_are_read_back)
{
    rl_ctx *c = boot();
    CHECK(c);
    for (uint32_t i = 0; i < 129u; i++) {
        rl_x86_wrmsr(c, 0x300u + i, 0x0123456789ABCDEFull ^ i);
        CHECK_EQ(c->pend.kind, RL_PEND_NONE);
    }
    rl_x86_wrmsr(c, 0x380u, 0xF0E1D2C3B4A59687ull);
    for (uint32_t i = 0; i < 128u; i++)
        CHECK_EQ(rl_x86_rdmsr(c, 0x300u + i), 0x0123456789ABCDEFull ^ i);
    CHECK_EQ(rl_x86_rdmsr(c, 0x380u), 0xF0E1D2C3B4A59687ull);
    CHECK_EQ(rl_x86_rdmsr(c, 0xFE), 0x508u);
    rl_xbox_destroy(m);
}
