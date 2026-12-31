/** @file test_graphics.c
 * @brief Exact shader selection from command state and guest memory.
 */
#include "graphics.h"
#include "draw.h"
#include "orbis_int.h"
#include "runner.h"
#include <stdlib.h>
#include <string.h>

static uint32_t image[130];
static unsigned descriptor_reads;

static bool read_code(uint64_t addr, void *dst, size_t bytes)
{
    if (addr == 0x20000)
        descriptor_reads++;
    if ((addr == 0x400014 || addr == 0x400018 || addr == 0x400020) && bytes == 32)
        return rl_orbis_read(addr, dst, bytes);
    if (addr < 0x10000 || addr - 0x10000 >= sizeof image || bytes > sizeof image - (addr - 0x10000))
        return false;
    memcpy(dst, (uint8_t *)image + (addr - 0x10000), bytes);
    return true;
}

static bool read_discard_mips(uint64_t address, void *out, size_t bytes)
{
    static const uint32_t buffer[8] = { 0x23000, 0, 48, 0x31014FAC };
    static const uint32_t tex[8] = {
        0x400, (3u << 30) | (56u << 20), (1u << 31) | (7u << 14) | 1u, 0x90010FAC, 0, 1u << 4,
    };
    static const uint32_t sampler[4] = { 18, 256u << 12, (5u << 20) | (2u << 26), 0 };
    if (address == 0x20000 && bytes == sizeof buffer)
        memcpy(out, buffer, bytes);
    else if (address == 0x23000 && bytes == sizeof tex)
        memcpy(out, tex, bytes);
    else if (address == 0x23020 && bytes == sizeof sampler)
        memcpy(out, sampler, bytes);
    else
        return read_code(address, out, bytes);
    return true;
}

static void set(rl_orbis_pm4 *p, unsigned reg, uint32_t value)
{
    CHECK(rl_orbis_pm4_set(p, reg >= 0xC000 ? RL_PM4_UCONFIG : reg >= 0xA000 ? RL_PM4_CONTEXT : RL_PM4_SH, reg, &value, 1));
}

enum { ATTR = 0x400000, DESC = 0x404000 };
static uint32_t attrs[4], slots[32][4];
static unsigned calls, fail_call;
static uint64_t addresses[5];
static size_t read_sizes[5];

static bool read_table(uint64_t address, void *out, size_t size)
{
    if (calls >= 5)
        return false;
    read_sizes[calls] = size;
    addresses[calls++] = address;
    if (calls == fail_call)
        return false;
    if (address == ATTR && (size == 4 || size == 8 || size == 16))
        memcpy(out, attrs, size);
    else if (address == ATTR + 8 && size == 4)
        memcpy(out, attrs + 2, 4);
    else if (address >= DESC && address < DESC + sizeof slots && !(address % 16) && size == 16)
        memcpy(out, slots[(address - DESC) / 16], 16);
    else
        return false;
    return true;
}

static void table_case(rl_orbis_pm4 *p, const rl_orbis_pm4_draw *d, const rl_orbis_graphics *s,
                       uint64_t attr, uint64_t desc, const char *reason)
{
    uint32_t abi[36] = { desc, desc >> 32, attr, attr >> 32 }, before[36], bytes = 0;
    memcpy(before, abi, sizeof abi);
    const rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    calls = 0;
    p->error[0] = 0;
    bool ok = rl_orbis_draw_window(p, &k, d, s, abi, &bytes);
    if (reason) {
        if (!strstr(p->error, reason))
            fprintf(stderr, "expected %s, got %s\n", reason, p->error);
        CHECK(!ok && strstr(p->error, reason));
        CHECK_EQ(bytes, 0);
        CHECK_EQ(memcmp(before, abi, sizeof abi), 0);
        return;
    }
    CHECK(ok && !p->error[0]);
    CHECK_EQ(calls, 4);
    CHECK_EQ(addresses[0], ATTR);
    CHECK_EQ(addresses[1], ATTR + 8);
    CHECK_EQ(addresses[2], DESC + 31 * 16);
    CHECK_EQ(addresses[3], DESC + 16);
    CHECK_EQ(abi[3], 0x1104AFAC);
    CHECK_EQ(abi[7], slots[1][3]);
    CHECK_EQ(abi[11], 0x110383E5);
    CHECK_EQ(abi[12], 0);
    CHECK_EQ(abi[13], 0);
    CHECK_EQ(abi[14], 1);
    CHECK_EQ(abi[15], 4);
    CHECK_EQ(abi[16], 0);
    CHECK_EQ(abi[17], 8);
    CHECK_EQ(abi[34], 0x800000);
    CHECK_EQ(bytes, 40);
}

TEST(orbis_graphics_rectangle_parameter_mask_link)
{
    static const uint32_t spv_header[] = { 0x07230203, 0x00010500, 0, 1, 0 };
    rl_orbis_graphics vs = { .stage = 2, .param_channels = { 0x3f },
                             .rect_param_spv = spv_header, .rect_param_spv_bytes = sizeof spv_header };
    rl_orbis_graphics ps = { .stage = 1, .ps_input_addr = 2, .requirements = RL_ORBIS_PS_PERSP_PARAM0,
                             .param_channels = { 0x3f } };
    rl_orbis_graphics_pair pair = { .vertex = &vs, .pixel = &ps };
    CHECK(rl_orbis_graphics_rectangle_parameters(&pair) && pair.rectangle_param1);
    pair = (rl_orbis_graphics_pair){ .vertex = &vs, .pixel = &ps };
    ps.param_channels[0] |= 0x40;
    CHECK(!rl_orbis_graphics_rectangle_parameters(&pair) && !pair.rectangle_param1);
    CHECK(strstr(pair.error, "PARAM1 shader reads unexported components 0x4"));
    pair.error[0] = 0;
    ps.param_channels[0] &= ~0x40u;
    vs.rect_param_spv = NULL;
    CHECK(!rl_orbis_graphics_rectangle_parameters(&pair) && !pair.rectangle_param1);
    CHECK(strstr(pair.error, "missing NGG rectangle parameter module"));
}

TEST(orbis_graphics_constructed_windows)
{
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .instances = 1, .count = 3 };
    const rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_graphics s = { .stage = 2, .requirements = RL_ORBIS_GS_RAW_BUFFER, .user_sgprs = 4,
                            .raw_pair = 1, .raw_base_lshift = 4, .raw_size_word = 2,
                            .raw_size_rshift = 12, .raw_size_lshift = 2, .raw_extra = { { 3, 3, 4, 16, 3 } } };
    uint32_t abi[36] = { 0x80003, 12u << 12, 0x100000, 6u << 16 }, size = 0;
    CHECK(rl_orbis_draw_window(p, &k, &d, &s, abi, &size));
    CHECK_EQ(abi[34], 0x800000);
    CHECK_EQ(size, 96);
    abi[3] = 5u << 16;
    CHECK(!rl_orbis_draw_window(p, &k, &d, &s, abi, &size));
    CHECK(strstr(p->error, "gap between raw windows"));
    p->error[0] = 0;
    abi[3] = 0;
    CHECK(!rl_orbis_draw_window(p, &k, &d, &s, abi, &size));
    CHECK(strstr(p->error, "span empty"));
    p->error[0] = 0;
    abi[3] = 8u << 16;
    abi[1] = 16u << 12;
    CHECK(rl_orbis_draw_window(p, &k, &d, &s, abi, &size));
    CHECK_EQ(size, 112);
    s.raw_size_lshift = 4;
    abi[1] = 4u << 12;
    CHECK(rl_orbis_draw_window(p, &k, &d, &s, abi, &size));
    CHECK_EQ(size, 112);
    s.raw_size_lshift = 32;
    CHECK(!rl_orbis_draw_window(p, &k, &d, &s, abi, &size));
    CHECK(strstr(p->error, "V# shift outside 32 bits"));
    p->error[0] = 0;
    s.raw_size_lshift = 4;
    s.raw_size_word = 5;
    CHECK(!rl_orbis_draw_window(p, &k, &d, &s, abi, &size));
    CHECK(strstr(p->error, "V# user indices"));
    p->error[0] = 0;
    s.raw_size_word = 2;
    s.raw_extra[0][2] = 5;
    CHECK(!rl_orbis_draw_window(p, &k, &d, &s, abi, &size));
    CHECK(strstr(p->error, "V# user indices"));
    rl_orbis_pm4_free(p);
}

static bool read_wide(uint64_t address, void *out, size_t size)
{
    calls++;
    if (calls == fail_call)
        return false;
    if (address == DESC + 32 && size == 32)
        memcpy(out, slots, size);
    else if (address == ATTR + 8 && size == 8)
        memcpy(out, (uint32_t[]){ ATTR + 32, 0 }, 8);
    else if (address == DESC + 80 && size == 16)
        memcpy(out, (uint32_t[]){ 1, 2, 3, 4 }, 16);
    else if (address == ATTR + 36 && size == 4)
        memcpy(out, (uint32_t[]){ 77 }, 4);
    else
        return false;
    return true;
}

static uint32_t partition_source;

static bool read_partition(uint64_t address, void *out, size_t size)
{
    calls++;
    if (calls == fail_call)
        return false;
    if (address == ATTR + 8 && size == 8) {
        memcpy(out, (uint32_t[]){ partition_source, 0 }, 8);
        partition_source = ATTR;
    } else if (address == DESC + 32 && size == 32)
        memcpy(out, (uint32_t[]){ 101, 102, 103, 104, 105, 106, 107, 108 }, 32);
    else
        return false;
    return true;
}

TEST(orbis_graphics_ngg_partition)
{
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(ATTR, RL_ORBIS_PAGE * 2, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = read_partition;
    const rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    for (unsigned pass = 0; pass < 20; pass++) {
        partition_source = DESC;
        rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .instances = 1, .count = 3,
                                .primitive = RL_ORBIS_PRIM_TRIANGLES };
        rl_orbis_graphics s = { .stage = 2, .wave_size = 64, .user_sgprs = 2,
                                .requirements = RL_ORBIS_GS_VERTEX_PASSTHROUGH | RL_ORBIS_GS_PARAM0,
                                .ngg_wide = { UINT32_MAX, 1, 8, 32, 3 } };
        uint32_t abi[36] = { ATTR, 0 }, bytes = 0;
        calls = 0;
        fail_call = pass == 3 ? 1 : pass == 4 ? 2 : 0;
        p->error[0] = 0;
        p->ordered_memory = pass != 0;
        if (pass == 2) {
            set(p, 0x2C8C, ATTR);
            set(p, 0x2C8D, 0);
        }
        if (pass == 5)
            d.count = 6;
        if (pass == 6)
            d.index_stride = 2;
        if (pass == 7)
            s.ngg_wide[1] = 3;
        if (pass == 8)
            s.ngg_wide[3]++;
        if (pass == 9)
            d.instances = 2;
        set(p, 0xC24A, pass == 10);
        set(p, 0xA102, pass == 11);
        set(p, 0xC25A, pass == 12);
        if (pass == 13)
            s.ngg_wide[4]++;
        if (pass == 14)
            s.ngg_wide[5] = 1;
        if (pass == 15)
            s.ngg_wide[6] = 1;
        if (pass == 16)
            d.restart = true;
        if (pass == 17)
            s.wave_size = 32;
        if (pass == 18)
            d.primitive = RL_ORBIS_PRIM_TRIANGLE_STRIP;
        if (pass == 19)
            s.raw_pair = 1;
        bool ok = rl_orbis_draw_window(p, &k, &d, &s, abi, &bytes);
        CHECK_EQ(ok, pass == 2);
        CHECK_EQ(partition_source, ok || pass == 4 || pass == 8 ? ATTR : DESC);
        CHECK_EQ(calls, pass == 2 || pass == 4 ? 2 : pass == 3 || pass == 8 ? 1 : 0);
        CHECK_EQ(bytes, 0);
        for (unsigned i = 0; i < 8; i++)
            CHECK_EQ(abi[24 + i], ok ? 101 + i : 0);
        if (ok) {
            CHECK(!p->error[0]);
        } else {
            const char *reason = pass == 1 ? "NGG partition missing user pair" :
                pass == 3 ? "NGG partition pointer unreadable" :
                pass == 4 ? "NGG partition data unreadable" :
                pass == 8 ? "NGG partition data address or alignment" :
                "NGG partition requires one ordered automatic triangle";
            CHECK(strstr(p->error, reason) == p->error);
            CHECK(strstr(p->error + strlen(reason), " at ") == p->error + strlen(reason));
        }
    }
    rl_orbis_pm4_free(p);
}

TEST(orbis_graphics_ngg_wide)
{
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(ATTR, RL_ORBIS_PAGE * 2, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = read_wide;
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .instances = 1, .count = 3 };
    const rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_graphics s = { .stage = 2, .user_sgprs = 4, .requirements = RL_ORBIS_GS_RAW_BUFFER,
                            .ngg_wide = { 1, 32, 3, 8, 16, 4, 4 } };
    fail_call = 0;
    for (unsigned pass = 0; pass < 19; pass++) {
        uint32_t abi[36] = { DESC, 0, ATTR, 0 }, bytes = 0;
        memcpy(slots[0], (uint32_t[]){ 0x800000, 8 << 16, 3, 0x11014FAC }, 16);
        memcpy(slots[1], (uint32_t[]){ DESC + 64, 0, 32, 0x30014FAC }, 16);
        p->error[0] = 0;
        calls = 0;
        if (pass == 1)
            p->ordered_memory = true;
        if (pass == 2)
            for (unsigned i = 0; i < 4; i++)
                set(p, 0x2C8C + i, abi[i]);
        if (pass == 3)
            slots[1][2]--;
        if (pass == 4)
            slots[0][1] = 4 << 16;
        if (pass == 5)
            slots[0][3] = 0x21014FAC;
        if (pass == 6)
            slots[0][3] = 0x31014FAC;
        if (pass == 7)
            slots[1][1] = 0x80000000;
        if (pass == 8)
            slots[0][3] = 0x01014FAC;
        if (pass == 9)
            slots[0][2] = UINT32_MAX;
        if (pass == 10)
            slots[0][0] = 0x800004;
        if (pass == 11) {
            slots[0][1] = 0;
            slots[0][2] = 24;
            slots[0][3] = 0x31014FAC;
        }
        if (pass == 12)
            slots[1][3] = 0x11014FAC;
        d.instances = pass == 13 ? 2 : 1;
        if (pass == 14)
            slots[0][2] = 0;
        if (pass == 15) {
            slots[0][0] = 0xFFFFFFF8;
            slots[0][1] |= 0xFFFF;
        }
        if (pass == 16)
            slots[1][1] = 4u << 16;
        if (pass == 17 || pass == 18) {
            s.user_sgprs = pass;
            for (unsigned i = 4; i < pass; i++)
                set(p, 0x2C8C + i, 0);
        }
        bool ok = rl_orbis_draw_window(p, &k, &d, &s, abi, &bytes);
        if (pass == 2 || pass == 8 || pass == 10 || pass == 11 || pass == 17) {
            CHECK(ok);
            CHECK_EQ(calls, 4);
            CHECK_EQ(bytes, 24);
            CHECK_EQ(abi[34], slots[0][0]);
            CHECK_EQ(abi[s.user_sgprs], slots[0][0]);
            CHECK_EQ(abi[s.user_sgprs + 14], 77);
        } else {
            CHECK(!ok && p->error[0]);
            CHECK_EQ(calls, (pass < 2 || pass == 13 || pass == 18) ? 0 : 1);
            CHECK_EQ(bytes, 0);
            CHECK_EQ(abi[4], 0);
        }
    }
    s.user_sgprs = 4;
    static const unsigned locations[] = { DESC + 32, ATTR + 8, DESC + 80, ATTR + 36, 0x800000 };
    for (unsigned i = 0; i < 5; i++) {
        for (unsigned depth = 0; depth < 2; depth++) {
            uint32_t abi[36] = { DESC, 0, ATTR, 0 }, bytes = 0;
            d.depth.test = depth != 0;
            rl_orbis_attachment target = { .address = locations[i], .pitch = 4, .storage_rows = 1, .bytes_per_pixel = 4 };
            d.depth.image = target;
            d.color[0].image = target;
            if (depth)
                d.color[0].image.bytes_per_pixel = 0;
            calls = 0;
            p->error[0] = 0;
            CHECK(!rl_orbis_draw_window(p, &k, &d, &s, abi, &bytes));
            CHECK(strstr(p->error, depth ? "overlaps depth" : "overlaps color"));
            CHECK_EQ(calls, i == 4 ? 1 : i);
            CHECK_EQ(bytes, 0);
            CHECK_EQ(abi[4], 0);
        }
    }
    d.depth.test = false;
    for (fail_call = 1; fail_call <= 4; fail_call++) {
        uint32_t abi[36] = { DESC, 0, ATTR, 0 }, bytes = 0;
        calls = 0;
        p->error[0] = 0;
        CHECK(!rl_orbis_draw_window(p, &k, &d, &s, abi, &bytes));
        CHECK(strstr(p->error, "unreadable"));
        CHECK_EQ(calls, fail_call);
        CHECK_EQ(bytes, 0);
        CHECK_EQ(abi[4], 0);
    }
    fail_call = 0;
    rl_orbis_pm4_free(p);
}

TEST(orbis_graphics_ordered_vertex_tables)
{
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(ATTR, RL_ORBIS_PAGE * 2, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = read_table;
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .instances = 1, .count = 3 };
    rl_orbis_vertex_tables t = { .version = 1, .attr_pair = 2, .desc_pair = 0, .count = 3,
                                 .attr_word = { 0, 2, 1 }, .dst_sel = { 0xFAC, 0xFAC, 0xFAC, 0x3E5 } };
    rl_orbis_graphics s = { .stage = 2, .user_sgprs = 4, .raw_pair = 1, .raw_size_word = 3, .raw_quads = 7,
                            .requirements = RL_ORBIS_GS_RAW_BUFFER | RL_ORBIS_GS_PARAM0 | RL_ORBIS_GS_VERTEX_PASSTHROUGH,
                            .formatted_fetch = 2, .tables = &t };
    attrs[0] = 31 | (74 << 7) | (4 << 14) | 0xF8000000u;
    attrs[1] = 31 | (3 << 5) | (56 << 7) | (8 << 14) | (1 << 26) | 0xF8000000u;
    attrs[2] = 1 | (2 << 5);
    memcpy(slots[31], (uint32_t[]){ 0x800000, 12 << 16, 3, 0x1107FFFF }, 16);
    memcpy(slots[1], (uint32_t[]){ 0x800000, 8 << 16, 3, 0x11040FAC }, 16);
    table_case(p, &d, &s, ATTR, DESC, "requires ordered");
    p->ordered_memory = true;
    for (unsigned i = 0; i < 4; i++) {
        table_case(p, &d, &s, ATTR, DESC, "missing user pair");
        set(p, 0x2C8C + i, 0);
    }
    table_case(p, &d, &s, ATTR, DESC, NULL);
    const uint32_t initial_control = slots[31][3], clear_level = initial_control & ~(1u << 24);
    slots[31][3] = clear_level;
    uint32_t level_abi[36] = { DESC, 0, ATTR, 0 }, level_bytes = 0;
    const rl_orbis_pm4_packet level_packet = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    calls = 0;
    bool level_ok = rl_orbis_draw_window(p, &level_packet, &d, &s, level_abi, &level_bytes);
    if (!level_ok)
        fprintf(stderr, "PS5 table RESOURCE_LEVEL clear: %s\n", p->error);
    CHECK(level_ok && !p->error[0]);
    CHECK_EQ(level_bytes, 40);
    CHECK_EQ(level_abi[3], 0x1004AFAC);
    CHECK_EQ(calls, 4);
    for (unsigned bit = 19; bit < 32; bit++) {
        if (bit == 24 || bit == 28 || bit == 29)
            continue;
        slots[31][3] = clear_level | (1u << bit);
        table_case(p, &d, &s, ATTR, DESC, "NGG indexed V#");
    }
    slots[31][3] = initial_control;
    const uint32_t fetch[] = { attrs[0], attrs[2], attrs[1] };
    for (unsigned i = 0; i < 3; i++) {
        for (unsigned j = 0; j < 3; j++) {
            if (i == j)
                continue;
            t.attr_word[0] = i;
            t.attr_word[1] = j;
            t.attr_word[2] = 3 - i - j;
            for (unsigned k = 0; k < 3; k++)
                attrs[t.attr_word[k]] = fetch[k];
            table_case(p, &d, &s, ATTR, DESC, NULL);
        }
    }
    t.attr_word[0] = 0;
    t.attr_word[1] = 2;
    t.attr_word[2] = 1;
    for (unsigned k = 0; k < 3; k++) {
        attrs[t.attr_word[k]] = fetch[k];
        uint32_t saved = t.attr_word[k];
        t.attr_word[k] = t.attr_word[(k + 1) % 3];
        table_case(p, &d, &s, ATTR, DESC, "table metadata");
        CHECK_EQ(calls, 0);
        t.attr_word[k] = UINT32_MAX;
        table_case(p, &d, &s, ATTR, DESC, "table metadata");
        CHECK_EQ(calls, 0);
        t.attr_word[k] = saved;
    }
    slots[1][3] = 0x1104022C;
    table_case(p, &d, &s, ATTR, DESC, NULL);
    for (fail_call = 1; fail_call <= 4; fail_call++)
        table_case(p, &d, &s, ATTR, DESC, "descriptor unreadable");
    fail_call = 0;
    s.tables = NULL;
    table_case(p, &d, &s, ATTR, DESC, "table version");
    s.tables = &t;
    t.version = 2;
    table_case(p, &d, &s, ATTR, DESC, "table version");
    t.version = 1;
    uint32_t *invalid[] = { &t.attr_pair, &t.desc_pair, &t.count, &t.attr_word[1], &s.raw_quads,
                            &s.raw_pair, &s.raw_size_word, &s.stage, &s.formatted_fetch };
    for (unsigned i = 0; i < sizeof invalid / sizeof *invalid; i++) {
        *invalid[i] ^= 1;
        table_case(p, &d, &s, ATTR, DESC, "table metadata");
        *invalid[i] ^= 1;
    }
    s.user_sgprs = 3;
    table_case(p, &d, &s, ATTR, DESC, "table metadata");
    s.user_sgprs = 33;
    table_case(p, &d, &s, ATTR, DESC, "table metadata");
    s.user_sgprs = 5;
    table_case(p, &d, &s, ATTR, DESC, NULL);
    s.user_sgprs = 4;
    t.dst_sel[3] |= 4096;
    table_case(p, &d, &s, ATTR, DESC, "table literal");
    t.dst_sel[3] = 2;
    table_case(p, &d, &s, ATTR, DESC, "format=56");
    t.dst_sel[3] = 0x3E5;
    const struct { uint64_t root; const char *why; } bad[] = {
        { 0, "table address" }, { ATTR + 1, "table address" }, { (UINT64_C(1) << 48) - 8, "table address" },
        { rl_orbis_vm()->size, "outside VM" },
        { DESC + RL_ORBIS_PAGE, "readable" },
    };
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) {
        table_case(p, &d, &s, bad[i].root, DESC, bad[i].why);
        table_case(p, &d, &s, ATTR, bad[i].root, bad[i].why);
    }
    attrs[0] |= 1 << 14;
    table_case(p, &d, &s, ATTR, DESC, "scalar offset");
    attrs[0] ^= 1 << 14;
    d.count = 6;
    table_case(p, &d, &s, ATTR, DESC, "draw shape");
    d.count = 3;
    d.instances = 2;
    table_case(p, &d, &s, ATTR, DESC, "draw shape");
    d.instances = 1;
    d.opcode = RL_PM4_DRAW_INDEX_2;
    table_case(p, &d, &s, ATTR, DESC, "draw shape");
    d.opcode = RL_PM4_DRAW_INDEX_AUTO;
    slots[1][2] = 2;
    table_case(p, &d, &s, ATTR, DESC, "record count");
    slots[1][2] = 3;
    slots[1][1] = 4 << 16;
    table_case(p, &d, &s, ATTR, DESC, "stride=4");
    slots[1][1] = 8 << 16;
    slots[1][3] = 0x1107FFAC;
    table_case(p, &d, &s, ATTR, DESC, "format=127");
    slots[1][3] = 0x11040FAC;
    slots[31][0] = 0xFFFFFFDC;
    slots[31][1] |= 65535;
    table_case(p, &d, &s, ATTR, DESC, "scalar offset");
    slots[31][0] = 0xFFFFFFE0;
    table_case(p, &d, &s, ATTR, DESC, "format=74");
    slots[31][0] = 0x800000;
    slots[31][1] = 12 << 16;
    rl_orbis_graphics old = { .stage = 2, .user_sgprs = 4, .raw_pair = 1, .raw_size_word = 3, .raw_quads = 1,
                              .requirements = RL_ORBIS_GS_RAW_BUFFER, .formatted_fetch = 1 };
    CHECK(!old.tables);
    uint32_t legacy[36] = { 0x800000, 8 << 16, 3, 0x11040FAC }, size = 0;
    const rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    calls = 0;
    p->error[0] = 0;
    p->ordered_memory = false;
    CHECK(rl_orbis_draw_window(p, &k, &d, &old, legacy, &size));
    CHECK_EQ(size, 24);
    CHECK_EQ(legacy[34], 0x800000);
    CHECK_EQ(calls, 0);
    old.typed_end[0] = 8;
    legacy[3] = 0x110146DA;
    CHECK(rl_orbis_draw_window(p, &k, &d, &old, legacy, &size));
    CHECK_EQ(size, 24);
    CHECK_EQ(legacy[3], 0x110146DA);
    legacy[3] = 0x11000FAC;
    CHECK(!rl_orbis_draw_window(p, &k, &d, &old, legacy, &size));
    CHECK(strstr(p->error, "NGG MTBUF unbound descriptor"));
    CHECK_EQ(calls, 0);
    p->error[0] = 0;
    old.typed_end[0] = 0;
    legacy[3] = 0x10040FAC;
    CHECK(!rl_orbis_draw_window(p, &k, &d, &old, legacy, &size));
    CHECK(strstr(p->error, "NGG indexed V#"));
    p->ordered_memory = true;
    table_case(p, &d, &s, ATTR, ATTR - 31 * 16, "overlaps attributes");
    d.color[0].image = (rl_orbis_attachment){ .address = ATTR, .pitch = 4, .storage_rows = 1, .bytes_per_pixel = 4 };
    table_case(p, &d, &s, ATTR, DESC, "overlaps color");
    d.color[0].image.address = DESC + 16;
    table_case(p, &d, &s, ATTR, DESC, "overlaps color");
    d.color[0].image.address = 0x800024;
    table_case(p, &d, &s, ATTR, DESC, "overlaps active attachment");
    d.color[0].image = (rl_orbis_attachment){ 0 };
    d.depth.test = true;
    d.depth.image = (rl_orbis_attachment){ .address = DESC + 16, .pitch = 4, .storage_rows = 1 };
    table_case(p, &d, &s, ATTR, DESC, "overlaps depth");
    d.depth.image.address = 0x800024;
    table_case(p, &d, &s, ATTR, DESC, "overlaps active attachment");
    d.depth.image.address = ATTR;
    table_case(p, &d, &s, ATTR, DESC, "overlaps depth");
    d.depth.test = false;
    d.depth.image = (rl_orbis_attachment){ 0 };
    for (unsigned n = 1; n <= 4; n *= 2) {
        t.count = n;
        s.raw_quads = (1u << n) - 1;
        for (unsigned i = 0; i < n; i++) {
            t.attr_word[i] = n - 1 - i;
            attrs[i] = i | (74u << 7) | (i << 16) | ((i & 1) << 26);
            memcpy(slots[i], slots[31], 16);
        }
        uint32_t abi[36] = { DESC, 0, ATTR, 0 }, bytes = 0;
        calls = 0;
        p->error[0] = 0;
        CHECK(rl_orbis_draw_window(p, &k, &d, &s, abi, &bytes));
        CHECK_EQ(calls, n + 1);
        CHECK_EQ(addresses[0], ATTR);
        CHECK_EQ(read_sizes[0], 4 * n);
        CHECK_EQ(bytes, 36 + 4 * (n - 1));
        for (unsigned i = 0; i < n; i++) {
            unsigned word = t.attr_word[i];
            CHECK_EQ(addresses[i + 1], DESC + word * 16);
            CHECK_EQ(abi[4 * n + i], word & 1);
            CHECK_EQ(abi[5 * n + i], 4 * word);
        }
        t.attr_word[n - 1] = n;
        table_case(p, &d, &s, ATTR, DESC, "out-of-range or repeated attribute word");
        CHECK_EQ(calls, 0);
        if (n > 1) {
            t.attr_word[n - 1] = t.attr_word[0];
            table_case(p, &d, &s, ATTR, DESC, "out-of-range or repeated attribute word");
            CHECK_EQ(calls, 0);
        }
    }
    for (unsigned n = 0; n <= 5; n += 5) {
        t.count = n;
        table_case(p, &d, &s, ATTR, DESC, "requires one to four attributes");
        CHECK_EQ(calls, 0);
    }
    rl_orbis_pm4_free(p);
}

static bool test_pixel_eval(uint32_t id, const void *data, bool (*word)(const void *, uint32_t, uint32_t *), uint32_t *out)
{
    uint32_t value;
    if (id == 0x80000000u && word(data, 4, &value)) {
        *out = value == 7;
        return true;
    }
    if (id == 0x80000001u && word(data, 3, &value)) {
        *out = value << 2;
        return true;
    }
    return id == 0x80000002u && word(data, 37, out);
}

TEST(orbis_graphics_pixel_loads)
{
    enum { ROOT = 0x600000, BUF = 0x800000 };
    CHECK_EQ(rl_orbis_init(NULL), 0);
    const uint32_t rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE;
    CHECK_EQ(rl_orbis_map_fixed(ROOT, RL_ORBIS_PAGE, rw), 0);
    CHECK_EQ(rl_orbis_map_fixed(BUF, RL_ORBIS_PAGE, rw), 0);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = rl_orbis_read;
    const rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 3, .instances = 1, .primitive = 7 };
    rl_orbis_pixel_load loads[] = {
        { .root = 1, .words = 4 },
        { .root = 33, .words = 2, .buffer = true, .index = 3, .shift = 2, .byte_offset = 4, .guard = 4, .value = 7, .equal = 1 },
    };
    rl_orbis_graphics s = { .stage = 1, .user_sgprs = 4, .pixel_loads = loads, .pixel_load_count = 2 };
    uint32_t user[4] = { ROOT, 0, 2, 7 }, flat[128] = { 0 };
    CHECK(rl_orbis_write(ROOT, (uint32_t[]){ BUF, 0x10000, 20, UINT32_MAX }, 16));
    CHECK(rl_orbis_write(BUF + 12, (uint32_t[]){ 42, 57 }, 8));
    unsigned reg = 0x2C0C - p->profile->ranges[RL_PM4_SH].first;
    for (unsigned i = 0; i < 4; i++)
        p->written[RL_PM4_SH][reg + i] = true;
    CHECK(!rl_orbis_pixel_loads(p, &k, &d, &s, user, flat));
    CHECK(strstr(p->error, "PS scalar memory order"));
    p->ordered_memory = true;
    p->error[0] = 0;
    CHECK(rl_orbis_pixel_loads(p, &k, &d, &s, user, flat));
    CHECK_EQ(flat[4], 42);
    CHECK_EQ(flat[5], 57);
    CHECK(rl_orbis_write(ROOT + 8, (uint32_t[]){ 19 }, 4));
    CHECK(!rl_orbis_pixel_loads(p, &k, &d, &s, user, flat));
    CHECK(strstr(p->error, "PS scalar buffer bounds"));
    p->error[0] = 0;
    user[3] = 0;
    CHECK(rl_orbis_pixel_loads(p, &k, &d, &s, user, flat));
    CHECK_EQ(flat[4], 0);
    CHECK_EQ(flat[5], 0);
    loads[1].guard = 37;
    CHECK(!rl_orbis_pixel_loads(p, &k, &d, &s, user, flat));
    CHECK(strstr(p->error, "PS scalar guard"));
    loads[1].guard = 4;
    user[3] = 7;
    CHECK(rl_orbis_write(ROOT + 8, (uint32_t[]){ 20 }, 4));
    const rl_orbis_pixel_load expected = loads[1];
    loads[1].guard = 0x80000000u;
    loads[1].value = 1;
    loads[1].index = 0x80000001u;
    loads[1].shift = 0;
    CHECK(!rl_orbis_pixel_loads(p, &k, &d, &s, user, flat));
    CHECK(strstr(p->error, "PS scalar guard"));
    p->error[0] = 0;
    s.pixel_eval = test_pixel_eval;
    CHECK(rl_orbis_pixel_loads(p, &k, &d, &s, user, flat));
    CHECK_EQ(flat[4], 42);
    CHECK_EQ(flat[5], 57);
    user[2] = 3;
    CHECK(!rl_orbis_pixel_loads(p, &k, &d, &s, user, flat));
    CHECK(strstr(p->error, "PS scalar buffer bounds"));
    p->error[0] = 0;
    user[2] = 0x3fffffffu;
    CHECK(!rl_orbis_pixel_loads(p, &k, &d, &s, user, flat));
    CHECK(strstr(p->error, "PS scalar offset"));
    p->error[0] = 0;
    user[2] = 2;
    p->written[RL_PM4_SH][reg + 2] = false;
    CHECK(!rl_orbis_pixel_loads(p, &k, &d, &s, user, flat));
    CHECK(strstr(p->error, "PS scalar missing root or index"));
    p->error[0] = 0;
    p->written[RL_PM4_SH][reg + 2] = true;
    loads[1].index = 0x80000002u;
    CHECK(!rl_orbis_pixel_loads(p, &k, &d, &s, user, flat));
    CHECK(strstr(p->error, "PS scalar missing root or index"));
    p->error[0] = 0;
    user[3] = 0;
    CHECK(rl_orbis_pixel_loads(p, &k, &d, &s, user, flat));
    CHECK_EQ(flat[4], 0);
    user[3] = 7;
    s.pixel_eval = NULL;
    loads[1] = expected;
    const rl_orbis_pixel_predicate predicates[] = {
        { .terms = { { .op = 2, .left = 4 }, { .op = 6, .left = 3 } } },
        { .terms = { { .op = 13, .left = 4 } } },
    };
    s.pixel_predicates = predicates;
    s.pixel_predicate_count = 2;
    s.rsrc1_mode = 0xc0000;
    s.wave_size = 64;
    s.requirements = RL_ORBIS_PS_DISCARD;
    loads[1].guard = UINT32_MAX;
    loads[1].value = 0;
    const uint32_t fp[] = { 0, 0x80000000, 1, 0x807fffff, 0x00800000, 0xff800000, 0x7fc00000, 0x7f800001 };
    for (unsigned j = 0; j < sizeof fp / sizeof *fp; ++j) {
        user[3] = fp[j];
        for (unsigned op = 0; op < 2; ++op) {
            loads[1].value = op;
            CHECK(rl_orbis_pixel_loads(p, &k, &d, &s, user, flat));
            CHECK_EQ(flat[4], ((j < 4) != (op != 0)) ? 42 : 0);
        }
    }
    loads[1].value = 0;
    loads[1].inner_guard = 37;
    CHECK(rl_orbis_pixel_loads(p, &k, &d, &s, user, flat));
    user[3] = 0;
    CHECK(!rl_orbis_pixel_loads(p, &k, &d, &s, user, flat));
    CHECK(strstr(p->error, "inner guard"));
    p->error[0] = 0;
    loads[1].inner_guard = 0;
    loads[1].value = 2;
    CHECK(!rl_orbis_pixel_loads(p, &k, &d, &s, user, flat));
    CHECK(strstr(p->error, "PS scalar guard"));
    p->error[0] = 0;
    loads[1] = expected;
    user[3] = 7;
    s.pixel_predicates = NULL;
    s.pixel_predicate_count = s.rsrc1_mode = s.wave_size = s.requirements = 0;
    const struct { rl_orbis_pixel_load load; const char *reason; } cases[] = {
        { { .root = 36, .words = 2, .buffer = true }, "missing root or index" },
        { { .root = 33, .words = 2, .buffer = true, .index = 37 }, "missing root or index" },
        { { .root = 33, .words = 2, .guard = 161 }, "PS scalar guard" },
        { { .root = 33, .words = 2, .buffer = true, .index = 3, .shift = 31 }, "PS scalar offset" },
        { { .root = 33, .words = 2, .buffer = true, .byte_offset = 1 }, "PS scalar offset" },
        { { .root = 33, .words = 3 }, "PS scalar load shape" },
        { { .root = 33, .words = 2, .shift = 1 }, "PS scalar load shape" },
    };
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++) {
        p->error[0] = 0;
        loads[1] = cases[i].load;
        CHECK(!rl_orbis_pixel_loads(p, &k, &d, &s, user, flat));
        CHECK(strstr(p->error, cases[i].reason));
    }
    loads[1] = expected;
    p->error[0] = 0;
    p->written[RL_PM4_SH][reg + 2] = false;
    CHECK(!rl_orbis_pixel_loads(p, &k, &d, &s, user, flat));
    CHECK(strstr(p->error, "missing root or index"));
    p->written[RL_PM4_SH][reg + 2] = true;
    p->error[0] = 0;
    d.color[0].image = (rl_orbis_attachment){ .address = BUF + 16, .pitch = 4, .storage_rows = 1, .bytes_per_pixel = 4 };
    CHECK(!rl_orbis_pixel_loads(p, &k, &d, &s, user, flat));
    CHECK(strstr(p->error, "overlaps color"));
    p->error[0] = 0;
    d.color[0].image = (rl_orbis_attachment){ 0 };
    d.depth.stencil_test = true;
    d.depth.stencil = (rl_orbis_attachment){ .address = BUF + 16, .pitch = 4, .storage_rows = 1 };
    CHECK(!rl_orbis_pixel_loads(p, &k, &d, &s, user, flat));
    CHECK(strstr(p->error, "overlaps depth"));
    d.depth.stencil_test = false;
    p->error[0] = 0;
    d.color[0].dcc_base = BUF + 16;
    d.color[0].dcc_bytes = 4;
    CHECK(!rl_orbis_pixel_loads(p, &k, &d, &s, user, flat));
    CHECK(strstr(p->error, "overlaps color DCC"));
    d.color[0].dcc_bytes = 0;
    static const struct { uint32_t lo, hi, count; const char *reason; } bad[] = {
        { BUF + 1, 0, 20, "address or alignment" },
        { BUF + RL_ORBIS_PAGE, 0, 20, "requires one readable block" },
        { 0xfffffff0u, 0xffffu, 20, "buffer bounds or stride" },
        { BUF, 0x20000u, 20, "buffer bounds or stride" },
    };
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) {
        p->error[0] = 0;
        CHECK(rl_orbis_write(ROOT, (uint32_t[]){ bad[i].lo, bad[i].hi, bad[i].count, 0 }, 16));
        CHECK(!rl_orbis_pixel_loads(p, &k, &d, &s, user, flat));
        CHECK(strstr(p->error, bad[i].reason));
    }
    CHECK(rl_orbis_write(ROOT, (uint32_t[]){ BUF, 0, 20, 0 }, 16));
    const rl_orbis_pixel_load guarded[] = {
        loads[0], loads[1], { .root = 33, .words = 1, .buffer = true, .index = 37 },
    };
    s.pixel_loads = guarded;
    s.pixel_load_count = 3;
    user[3] = 0;
    p->error[0] = 0;
    CHECK(!rl_orbis_pixel_loads(p, &k, &d, &s, user, flat));
    CHECK(strstr(p->error, "missing root or index"));
    CHECK_EQ(flat[4], 0);
    CHECK_EQ(flat[5], 0);
    rl_orbis_pm4_free(p);
}

static bool change_loop_limit_after_read(uint64_t addr, void *dst, size_t bytes)
{
    if (!rl_orbis_read(addr, dst, bytes))
        return false;
    return bytes != 64 || rl_orbis_write(addr, (uint32_t[]){ UINT32_MAX }, 4);
}

TEST(orbis_graphics_ngg_mixed_roots)
{
    enum { ROOT = 0x600000, BUF = 0x800000 };
    CHECK_EQ(rl_orbis_init(NULL), 0);
    const uint32_t rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE;
    CHECK_EQ(rl_orbis_map_fixed(ROOT, RL_ORBIS_PAGE, rw), 0);
    CHECK_EQ(rl_orbis_map_fixed(BUF, RL_ORBIS_PAGE, rw), 0);
    CHECK(rl_orbis_write(ROOT + 32, (uint32_t[]){ BUF, 0, 80, 0 }, 16));
    CHECK(rl_orbis_write(ROOT + 96, (uint32_t[]){ BUF + 64, 0, 80, 0 }, 16));
    CHECK(rl_orbis_write(BUF + 16, (uint32_t[]){ 1 }, 4));
    CHECK(rl_orbis_write(BUF + 80, (uint32_t[]){ 7 }, 4));
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->ordered_memory = true;
    p->read = rl_orbis_read;
    const rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw d = { .count = 3, .instances = 1, .primitive = RL_ORBIS_PRIM_TRIANGLES };
    rl_orbis_vertex_tables t = { .version = 2, .constant_count = 2, .constant_pair = { 0, 2 },
        .constant = { { 2, 32, 16 }, { 2, 32, 16 } }, .loop_nodes = 16, .loop_count = 2,
        .loops = { { 0, 0, 4 }, { 1, 3, 4 } } };
    uint32_t user[4] = { ROOT, 0, ROOT + 64, 0 }, values[64];
    CHECK(rl_orbis_draw_constants(p, &k, &d, &t, user, 6, values));
    CHECK_EQ(values[0], 1);
    CHECK_EQ(values[16], 7);
    user[2] = ROOT;
    CHECK(rl_orbis_draw_constants(p, &k, &d, &t, user, 6, values));
    CHECK_EQ(values[16], 1);
    user[2] = ROOT + 64;
    CHECK(rl_orbis_write(BUF + 80, (uint32_t[]){ UINT32_MAX }, 4));
    CHECK(!rl_orbis_draw_constants(p, &k, &d, &t, user, 6, values));
    CHECK(strstr(p->error, "exceeds budget"));
    p->error[0] = 0;
    CHECK(rl_orbis_write(ROOT + 104, (uint32_t[]){ 79 }, 4));
    CHECK(!rl_orbis_draw_constants(p, &k, &d, &t, user, 6, values));
    CHECK(strstr(p->error, "constant buffer bounds"));
    p->error[0] = 0;
    CHECK(!rl_orbis_draw_constants(p, &k, &d, &t, user, 3, values));
    CHECK(strstr(p->error, "constant user"));
    p->error[0] = 0;
    t.constant_pair[1] = 4;
    CHECK(!rl_orbis_draw_constants(p, &k, &d, &t, user, 6, values));
    CHECK(strstr(p->error, "constant user"));
    rl_orbis_pm4_free(p);
}

TEST(orbis_graphics_ngg_loop_work)
{
    enum { ROOT = 0x600000, BUF = 0x800000 };
    CHECK_EQ(rl_orbis_init(NULL), 0);
    const uint32_t rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE;
    CHECK_EQ(rl_orbis_map_fixed(ROOT, RL_ORBIS_PAGE, rw), 0);
    CHECK_EQ(rl_orbis_map_fixed(BUF, RL_ORBIS_PAGE, rw), 0);
    CHECK(rl_orbis_write(ROOT + 32, (uint32_t[]){ BUF, 0, 80, 0 }, 16));
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->ordered_memory = true;
    p->read = change_loop_limit_after_read;
    const rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw d = { .count = 3, .instances = 1, .primitive = RL_ORBIS_PRIM_TRIANGLES };
    rl_orbis_vertex_tables t = { .version = 2, .constant_count = 1, .constant = { { 2, 32, 16 } },
        .loop_nodes = 16, .loop_count = 1, .loops = { { 0, 3, 4 } } };
    uint32_t values[64], changed;
    const uint32_t limits[] = { 0, 3, 4, 50, 65535 };
    for (unsigned i = 0; i < sizeof limits / sizeof *limits; ++i) {
        CHECK(rl_orbis_write(BUF + 16, limits + i, 4));
        CHECK(rl_orbis_draw_constants(p, &k, &d, &t, (uint32_t[4]){ ROOT }, 6, values));
        CHECK_EQ(values[0], limits[i]);
        CHECK(rl_orbis_read(BUF + 16, &changed, 4));
        CHECK_EQ(changed, UINT32_MAX);
    }
    p->read = rl_orbis_read;
    CHECK(rl_orbis_write(BUF + 16, (uint32_t[]){ 65536 }, 4));
    CHECK(!rl_orbis_draw_constants(p, &k, &d, &t, (uint32_t[4]){ ROOT }, 6, values));
    CHECK(strstr(p->error, "NGG loop draw work exceeds budget"));
    p->error[0] = 0;
    CHECK(rl_orbis_write(BUF + 16, (uint32_t[]){ 65535 }, 4));
    d.count = 6;
    CHECK(!rl_orbis_draw_constants(p, &k, &d, &t, (uint32_t[4]){ ROOT }, 6, values));
    CHECK(strstr(p->error, "exceeds budget"));
    p->error[0] = 0;
    d.count = 3;
    d.instances = 2;
    CHECK(!rl_orbis_draw_constants(p, &k, &d, &t, (uint32_t[4]){ ROOT }, 6, values));
    CHECK(strstr(p->error, "exceeds budget"));
    p->error[0] = 0;
    d.instances = 1;
    t.loop_count = 2;
    t.loops[1] = t.loops[0];
    CHECK(!rl_orbis_draw_constants(p, &k, &d, &t, (uint32_t[4]){ ROOT }, 6, values));
    CHECK(strstr(p->error, "exceeds budget"));
    p->error[0] = 0;
    t.loops[1].slot = 1;
    CHECK(!rl_orbis_draw_constants(p, &k, &d, &t, (uint32_t[4]){ ROOT }, 6, values));
    CHECK(strstr(p->error, "NGG loop full snapshot slot missing"));
    p->error[0] = 0;
    t.loop_count = 1;
    t.loops[0].slot = 1;
    t.constant_count = 2;
    t.constant[1] = t.constant[0];
    t.constant[1].offset = 0;
    CHECK(rl_orbis_write(BUF, (uint32_t[]){ 65536 }, 4));
    CHECK(!rl_orbis_draw_constants(p, &k, &d, &t, (uint32_t[4]){ ROOT }, 6, values));
    CHECK(strstr(p->error, "exceeds budget"));
    CHECK_EQ(values[16], 65536);
    p->error[0] = 0;
    t.loops[0].slot = 0;
    t.constant_count = 1;
    d.instances = UINT32_MAX;
    d.count = UINT32_MAX;
    CHECK(!rl_orbis_draw_constants(p, &k, &d, &t, (uint32_t[4]){ ROOT }, 6, values));
    CHECK(strstr(p->error, "NGG loop draw work overflow"));
    p->error[0] = 0;
    d.count = 3;
    CHECK(rl_orbis_write(BUF + 16, (uint32_t[]){ UINT32_MAX }, 4));
    CHECK(!rl_orbis_draw_constants(p, &k, &d, &t, (uint32_t[4]){ ROOT }, 6, values));
    CHECK(strstr(p->error, "NGG loop draw work overflow"));
    p->error[0] = 0;
    d.instances = 1;
    CHECK(rl_orbis_write(ROOT + 32, (uint32_t[]){ BUF + RL_ORBIS_PAGE }, 4));
    CHECK(!rl_orbis_draw_constants(p, &k, &d, &t, (uint32_t[4]){ ROOT }, 6, values));
    CHECK(strstr(p->error, "NGG loop limit requires one readable block"));
    p->error[0] = 0;
    t = (rl_orbis_vertex_tables){ .version = 2, .constant_count = 2,
        .constant = { { 2, 32, 16 }, { 2, 32, 80 } }, .loop_nodes = 17, .loop_count = 2,
        .loops = { { 0, 0, 4 }, { 1, 3, 4 } } };
    CHECK(rl_orbis_write(ROOT + 32, (uint32_t[]){ BUF, 0, 144, 0 }, 16));
    CHECK(rl_orbis_write(BUF + 16, (uint32_t[]){ 1 }, 4));
    CHECK(rl_orbis_write(BUF + 80, (uint32_t[]){ 65533 }, 4));
    CHECK(rl_orbis_draw_constants(p, &k, &d, &t, (uint32_t[4]){ ROOT }, 6, values));
    CHECK_EQ(values[0], 1);
    CHECK_EQ(values[16], 65533);
    CHECK(rl_orbis_write(BUF + 80, (uint32_t[]){ 65534 }, 4));
    CHECK(!rl_orbis_draw_constants(p, &k, &d, &t, (uint32_t[4]){ ROOT }, 6, values));
    CHECK(strstr(p->error, "NGG loop draw work exceeds budget"));
    p->error[0] = 0;
    CHECK(rl_orbis_write(ROOT + 40, (uint32_t[]){ 143 }, 4));
    CHECK(!rl_orbis_draw_constants(p, &k, &d, &t, (uint32_t[4]){ ROOT }, 6, values));
    CHECK(strstr(p->error, "NGG constant buffer bounds"));
    rl_orbis_pm4_free(p);
}

TEST(orbis_graphics_indexed_buffer_constants)
{
    enum { ROOT = 0x600000, BUF = 0x800000 };
    CHECK_EQ(rl_orbis_init(NULL), 0);
    const uint32_t rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE;
    CHECK_EQ(rl_orbis_map_fixed(ROOT, RL_ORBIS_PAGE, rw), 0);
    CHECK_EQ(rl_orbis_map_fixed(BUF, RL_ORBIS_PAGE, rw), 0);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = rl_orbis_read;
    p->ordered_memory = true;
    const rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw d = { .count = 3, .instances = 1, .primitive = RL_ORBIS_PRIM_TRIANGLES };
    rl_orbis_vertex_tables t = { .version = 4, .count = 2, .constant_count = 2,
        .constant = { { 2, 16, 0 }, { 1, 0, 64 } } };
    uint32_t output[64], expected[32], user[4] = { 0, 0, ROOT, 0 };
    for (unsigned i = 0; i < 32; ++i)
        expected[i] = 17 + i;
    CHECK(rl_orbis_write(BUF, expected, sizeof expected));
    CHECK(rl_orbis_write(ROOT, (uint32_t[]){ BUF, 0 }, 8));
    CHECK(rl_orbis_write(ROOT + 16, (uint32_t[]){ BUF, 0, 64, 0 }, 16));
    CHECK(rl_orbis_draw_constants(p, &k, &d, &t, user, 8, output));
    CHECK_EQ(memcmp(expected, output, sizeof expected), 0);
    t.indexed_narrow_mask = 1;
    CHECK(!rl_orbis_draw_constants(p, &k, &d, &t, user, 8, output));
    CHECK(strstr(p->error, "NGG indexed matrix constant metadata"));
    p->error[0] = 0;
    t.indexed_narrow_mask = 0;
    CHECK(rl_orbis_write(ROOT + 24, (uint32_t[]){ 63 }, 4));
    CHECK(!rl_orbis_draw_constants(p, &k, &d, &t, user, 8, output));
    CHECK(strstr(p->error, "NGG constant buffer bounds"));
    rl_orbis_pm4_free(p);
}

TEST(orbis_graphics_indexed_four_word_pointer)
{
    enum { ROOT = 0x600000, BUF = 0x800000, END = BUF + RL_ORBIS_PAGE };
    CHECK_EQ(rl_orbis_init(NULL), 0);
    const uint32_t rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE;
    CHECK_EQ(rl_orbis_map_fixed(ROOT, RL_ORBIS_PAGE, rw), 0);
    CHECK_EQ(rl_orbis_map_fixed(BUF, RL_ORBIS_PAGE, rw), 0);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = rl_orbis_read;
    p->ordered_memory = true;
    const rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw d = { .count = 3, .instances = 1, .primitive = RL_ORBIS_PRIM_TRIANGLES };
    rl_orbis_vertex_tables t = { .version = 4, .count = 2, .constant_count = 4, .indexed_narrow_mask = 8,
        .constant = { { 1, 0, 0 }, { 1, 0, 128 }, { 3, 0, 192 }, { 1, 0, 64 } } };
    uint32_t output[64], expected[16] = { 1, 2, 3, 4 }, user[4] = { 0, 0, ROOT, 0 };
    memset(output, 0xff, sizeof output);
    CHECK(rl_orbis_write(END - 16, expected, 16));
    CHECK(rl_orbis_write(ROOT, (uint32_t[]){ END - 208, 0 }, 8));
    CHECK(rl_orbis_draw_constants(p, &k, &d, &t, user, 8, output));
    CHECK_EQ(memcmp(expected, output + 32, sizeof expected), 0);
    t.indexed_narrow_mask |= 4;
    CHECK(!rl_orbis_draw_constants(p, &k, &d, &t, user, 8, output));
    CHECK(strstr(p->error, "NGG indexed matrix constant metadata"));
    t.indexed_narrow_mask = 8;
    p->error[0] = 0;
    t.constant[2].offset += 4;
    CHECK(!rl_orbis_draw_constants(p, &k, &d, &t, user, 8, output));
    CHECK(strstr(p->error, "NGG constant values requires one readable block"));
    rl_orbis_pm4_free(p);
}

TEST(orbis_graphics_eight_word_pointer)
{
    enum { ROOT = 0x600000, BUF = 0x800000, END = BUF + RL_ORBIS_PAGE };
    CHECK_EQ(rl_orbis_init(NULL), 0);
    const uint32_t rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE;
    CHECK_EQ(rl_orbis_map_fixed(ROOT, RL_ORBIS_PAGE, rw), 0);
    CHECK_EQ(rl_orbis_map_fixed(BUF, RL_ORBIS_PAGE, rw), 0);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = rl_orbis_read;
    p->ordered_memory = true;
    const rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw d = { .count = 3, .instances = 1, .primitive = RL_ORBIS_PRIM_TRIANGLES };
    rl_orbis_vertex_tables t = { .version = 2, .count = 3, .constant_count = 1, .constant = { { 4, 48, 352 } } };
    uint32_t output[64], expected[16] = { 1, 2, 3, 4, 5, 6, 7, 8 }, user[4] = { ROOT };
    memset(output, 0xff, sizeof output);
    CHECK(rl_orbis_write(END - 32, expected, 32));
    CHECK(rl_orbis_write(ROOT + 48, (uint32_t[]){ END - 384, 0 }, 8));
    CHECK(rl_orbis_draw_constants(p, &k, &d, &t, user, 6, output));
    CHECK_EQ(memcmp(expected, output, sizeof expected), 0);
    t.constant[0].offset += 4;
    CHECK(!rl_orbis_draw_constants(p, &k, &d, &t, user, 6, output));
    CHECK(strstr(p->error, "NGG constant values requires one readable block"));
    rl_orbis_pm4_free(p);
}

TEST(orbis_graphics_matrix_constants)
{
    enum { ROOT = 0x600000, BUF = 0x800000, PTR = 0x900000 };
    CHECK_EQ(rl_orbis_init(NULL), 0);
    const uint32_t rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE;
    CHECK_EQ(rl_orbis_map_fixed(ROOT, RL_ORBIS_PAGE, rw), 0);
    CHECK_EQ(rl_orbis_map_fixed(BUF, RL_ORBIS_PAGE, rw), 0);
    CHECK_EQ(rl_orbis_map_fixed(PTR, RL_ORBIS_PAGE, rw), 0);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = rl_orbis_read;
    const rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 3, .instances = 1, .primitive = 7 };
    rl_orbis_vertex_tables t = { .version = 2, .constant_count = 3,
        .constant = { { 2, 0, 12 }, { 1, 48, 352 }, { 0, 0, 128 } } };
    uint32_t output[64] = { 0 }, expected[48];
    for (unsigned i = 0; i < 48; i++)
        expected[i] = (i << 20) | (47 - i);
    CHECK(rl_orbis_write(BUF + 12, expected, 64));
    CHECK(rl_orbis_write(PTR + 352, expected + 16, 64));
    CHECK(rl_orbis_write(ROOT + 128, expected + 32, 64));
    CHECK(rl_orbis_write(ROOT + 48, (uint32_t[]){ PTR, 0 }, 8));
    CHECK(rl_orbis_write(ROOT, (uint32_t[]){ BUF, 0x10000, 76, UINT32_MAX }, 16));
    CHECK(!rl_orbis_draw_constants(p, &k, &d, &t, (uint32_t[4]){ ROOT }, 6, output));
    CHECK(strstr(p->error, "NGG constant metadata or memory order"));
    p->ordered_memory = true;
    p->error[0] = 0;
    CHECK(rl_orbis_draw_constants(p, &k, &d, &t, (uint32_t[4]){ ROOT }, 6, output));
    CHECK_EQ(memcmp(expected, output, sizeof expected), 0);
    CHECK_EQ(output[48], 0);
    for (unsigned bit = 30; bit <= 31; bit++) {
        CHECK(rl_orbis_write(ROOT + 4, (uint32_t[]){ 0x10000 | (1u << bit) }, 4));
        CHECK(!rl_orbis_draw_constants(p, &k, &d, &t, (uint32_t[4]){ ROOT }, 6, output));
        CHECK(strstr(p->error, "NGG constant buffer bounds, stride or alignment"));
        p->error[0] = 0;
    }
    CHECK(rl_orbis_write(ROOT + 4, (uint32_t[]){ 0x10000 }, 4));
    CHECK(rl_orbis_write(ROOT + 8, (uint32_t[]){ 75 }, 4));
    CHECK(!rl_orbis_draw_constants(p, &k, &d, &t, (uint32_t[4]){ ROOT }, 6, output));
    CHECK(strstr(p->error, "NGG constant buffer bounds"));
    CHECK(rl_orbis_write(ROOT + 8, (uint32_t[]){ 76 }, 4));
    p->error[0] = 0;
    CHECK(rl_orbis_write(ROOT + 48, (uint32_t[]){ PTR + RL_ORBIS_PAGE - 356, 0 }, 8));
    CHECK(!rl_orbis_draw_constants(p, &k, &d, &t, (uint32_t[4]){ ROOT }, 6, output));
    CHECK(strstr(p->error, "NGG constant values requires one readable block"));
    CHECK(rl_orbis_write(ROOT + 48, (uint32_t[]){ PTR, 0 }, 8));
    p->error[0] = 0;
    d.color[0].image = (rl_orbis_attachment){ .address = BUF + 72, .pitch = 4, .storage_rows = 1, .bytes_per_pixel = 4 };
    CHECK(!rl_orbis_draw_constants(p, &k, &d, &t, (uint32_t[4]){ ROOT }, 6, output));
    CHECK(strstr(p->error, "NGG constant values overlaps color"));
    rl_orbis_pm4_free(p);
}

TEST(orbis_graphics_strip_constant_width)
{
    enum { ROOT = 0x600000, BUF = 0x800000, END = BUF + RL_ORBIS_PAGE };
    CHECK_EQ(rl_orbis_init(NULL), 0);
    const uint32_t rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE;
    CHECK_EQ(rl_orbis_map_fixed(ROOT, RL_ORBIS_PAGE, rw), 0);
    CHECK_EQ(rl_orbis_map_fixed(BUF, RL_ORBIS_PAGE, rw), 0);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->ordered_memory = true;
    p->read = rl_orbis_read;
    set(p, 0xA2D5, 1u << 13);
    const rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .count = 4, .instances = 1,
                            .primitive = RL_ORBIS_PRIM_TRIANGLE_STRIP };
    rl_orbis_vertex_tables t = { .version = 5, .constant_count = 3, .count = 3, .attr_pair = 4, .desc_pair = 2,
        .constant = { { 0, 0, 128 }, { 0, 0, 192 }, { 3, 20, 12 } }, .constant_words = { 16, 16, 4 } };
    uint32_t output[64], expected[48] = { 0 };
    for (unsigned i = 0; i < 36; ++i)
        expected[i] = i + 1;
    CHECK(rl_orbis_write(ROOT + 128, expected, 128));
    CHECK(rl_orbis_write(END - 16, expected + 32, 16));
    CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
    CHECK(!rl_orbis_draw_constants(p, &k, &d, &t, (uint32_t[4]){ ROOT }, 6, output));
    CHECK(strstr(p->error, "AgcFilledNgg"));
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "AgcFilledNgg", 1), 0);
    const unsigned offsets[][2] = { { 20, 12 }, { 72, 124 } };
    for (unsigned i = 0; i < 2; ++i) {
        p->error[0] = 0;
        t.constant[2].root_offset = offsets[i][0];
        t.constant[2].offset = offsets[i][1];
        CHECK(rl_orbis_write(ROOT + offsets[i][0], (uint32_t[]){ END - 16 - offsets[i][1], 0 }, 8));
        memset(output, 0xff, sizeof output);
        CHECK(rl_orbis_draw_constants(p, &k, &d, &t, (uint32_t[4]){ ROOT }, 6, output));
        CHECK_EQ(memcmp(expected, output, sizeof expected), 0);
        CHECK_EQ(output[48], UINT32_MAX);
    }
    const struct { uint32_t *field, value; const char *stop; } bad[] = {
        { &t.constant_words[2], 16, "NGG strip constant width" },
        { &t.constant_words[0], 4, "NGG strip constant width" },
        { &t.constant[2].kind, 1, "NGG strip constant width" },
        { &t.constant[2].root_offset, 74, "NGG strip constant offset" },
        { &t.constant[2].offset, 126, "NGG strip constant offset" },
        { &t.constant[2].root_offset, 1u << 20, "NGG strip constant offset" },
        { &t.constant[2].offset, 1u << 20, "NGG strip constant offset" },
        { &t.constant[2].offset, 128, "NGG constant values requires one readable block" },
        { &t.version, 2, "NGG constant path metadata" },
        { &t.version, 6, "NGG constant metadata or memory order" },
    };
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; ++i) {
        p->error[0] = 0;
        uint32_t saved = *bad[i].field;
        *bad[i].field = bad[i].value;
        CHECK(!rl_orbis_draw_constants(p, &k, &d, &t, (uint32_t[4]){ ROOT }, 6, output));
        CHECK(strstr(p->error, bad[i].stop));
        *bad[i].field = saved;
    }
    rl_orbis_graphics s = { .stage = 2, .formatted_fetch = 2, .tables = &t, .user_sgprs = 5 };
    table_case(p, &d, &s, ATTR, DESC, "NGG strip user");
    s.user_sgprs = 33;
    table_case(p, &d, &s, ATTR, DESC, "NGG strip user");
    CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
    rl_orbis_pm4_free(p);
}

static unsigned global_reads;
static uint64_t global_read_address;
static size_t global_read_size;

static bool read_global_pointer(uint64_t address, void *out, size_t size)
{
    global_reads++;
    global_read_address = address;
    global_read_size = size;
    return rl_orbis_read(address, out, size);
}

static void global_span_case(rl_orbis_pm4 *p, const rl_orbis_pm4_draw *d,
                             const rl_orbis_vertex_tables *t, const uint32_t *packed, const uint32_t *abi,
                             const char *stop, unsigned reads, uint64_t expected_addr, uint32_t expected_size)
{
    const rl_orbis_pm4_packet k = { .opcode = RL_PM4_DRAW_INDEX_2 };
    const uint64_t sentinel_addr = UINT64_C(0x123456789ABCDEF0);
    const uint32_t sentinel_size = 0xA5A5A5A5u;
    uint64_t addr = sentinel_addr;
    uint32_t size = sentinel_size;
    p->error[0] = 0;
    global_reads = 0;
    const uint16_t indices[] = { 2, 0, 2 };
    bool ok = rl_orbis_draw_global_span(p, &k, d, t, packed, abi, indices, &addr, &size);
    if (stop) {
        if (ok || !strstr(p->error, stop))
            fprintf(stderr, "expected %s, got %s\n", stop, p->error);
        CHECK(!ok && strstr(p->error, stop));
        CHECK_EQ(addr, sentinel_addr);
        CHECK_EQ(size, sentinel_size);
    } else {
        if (!ok)
            fprintf(stderr, "GLOBAL span: %s\n", p->error);
        CHECK(ok && !p->error[0]);
        CHECK_EQ(addr, expected_addr);
        CHECK_EQ(size, expected_size);
    }
    CHECK_EQ(global_reads, reads);
    if (ok || (reads && !t->global_stride)) {
        CHECK_EQ(global_read_address, (abi[2] | ((uint64_t)abi[3] << 32)) + t->global_pointer_offset);
        CHECK_EQ(global_read_size, 8);
    }
}

static bool read_gpu_global_pointer(uint64_t address, void *out, size_t size)
{
    global_reads++;
    global_read_address = address;
    global_read_size = size;
    return rl_orbis_agc_read(address, out, size);
}

TEST(orbis_graphics_global_gpu_only)
{
    const uint64_t tile = 65536, root = UINT64_C(0x200010000), rows = root + 16;
    CHECK_EQ(rl_orbis_init_ps5_space(NULL, false, 0), 0);
    const uint64_t io = rl_orbis_kernel_alloc(RL_ORBIS_PAGE);
    CHECK(io);
    CHECK_EQ(rl_orbis_direct_allocate(tile, 2 * tile, tile, tile, 12, io), 0);
    CHECK(rl_orbis_write(io, &root, sizeof root));
    CHECK_EQ(rl_orbis_reserve_range(io, tile, true, false, 0), 0);
    CHECK_EQ(rl_orbis_direct_map_gpu(io, tile), 0);
    CHECK(rl_orbis_agc_write(root, &rows, sizeof rows));
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p);
    p->read = read_gpu_global_pointer;
    p->ordered_memory = true;
    const rl_orbis_pm4_draw d = { 0 };
    const rl_orbis_vertex_tables t = { .version = 3, .indexed = 1, .count = 1, .global_rows = 1 };
    const uint32_t packed[36] = { [3] = (56 << 12) | 0xFAC };
    const uint32_t abi[36] = { [2] = (uint32_t)root, [3] = (uint32_t)(root >> 32) };
    global_span_case(p, &d, &t, packed, abi, NULL, 1, rows, 16);
    rl_orbis_pm4_free(p);
}

static void global_static_span(uint32_t rows)
{
    enum { ROOT = 0x600000, END = 0x810000 };
    CHECK_EQ(rl_orbis_init(NULL), 0);
    const uint32_t rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE;
    CHECK_EQ(rl_orbis_map_fixed(ROOT, RL_ORBIS_PAGE, rw), 0);
    CHECK_EQ(rl_orbis_map_fixed(END - 65536, 65536, rw), 0);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p);
    p->read = read_global_pointer;
    p->ordered_memory = true;
    const rl_orbis_pm4_draw d = { .instances = 1, .count = 3903 };
    rl_orbis_vertex_tables t = { .version = 3, .indexed = 1, .count = 3, .global_channel = 2, .global_rows = rows };
    const uint32_t packed[36] = { [3] = (56 << 12) | 0xFAC };
    const uint32_t abi[36] = { [2] = ROOT };
    uint64_t base = END - rows * 16;
    CHECK(rl_orbis_write(ROOT, &base, sizeof base));
    global_span_case(p, &d, &t, packed, abi, NULL, 1, base, rows * 16);
    base += 16;
    CHECK(rl_orbis_write(ROOT, &base, sizeof base));
    global_span_case(p, &d, &t, packed, abi, "NGG GLOBAL unreadable snapshot tail", 1, 0, 0);
    rl_orbis_pm4_free(p);
}

TEST(orbis_graphics_global_static_1025)
{
    global_static_span(1025);
}

TEST(orbis_graphics_global_static_1536)
{
    global_static_span(1536);
}

TEST(orbis_graphics_global_static_limit)
{
    global_static_span(4096);
}

TEST(orbis_graphics_global_span_boundaries)
{
    enum { ROOT = 0x600000, ROWS = 0x800000, RGBA8_UNORM = 56 << 12 };
    const uint64_t pointer = ROOT + RL_ORBIS_PAGE - 8;
    const uint64_t last_row = ROWS + RL_ORBIS_PAGE - 16;
    const char *format = "NGG GLOBAL index attribute must be RGBA8 UNORM";
    CHECK_EQ(rl_orbis_init(NULL), 0);
    const uint32_t rw = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE;
    CHECK_EQ(rl_orbis_map_fixed(ROOT, RL_ORBIS_PAGE, rw), 0);
    CHECK_EQ(rl_orbis_map_fixed(ROWS, RL_ORBIS_PAGE, rw), 0);
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p);
    p->read = read_global_pointer;
    p->ordered_memory = true;
    rl_orbis_pm4_draw d = { .opcode = RL_PM4_DRAW_INDEX_2, .primitive = RL_ORBIS_PRIM_TRIANGLES,
        .index_stride = 2, .instances = 1, .count = 3 };
    rl_orbis_vertex_tables t = { .version = 3, .indexed = 1, .attr_pair = 6, .desc_pair = 4,
        .count = 1, .global_rows = 1 };
    uint32_t packed[36] = { [3] = RGBA8_UNORM | 0xFAC };
    uint32_t abi[36] = { [2] = (uint32_t)pointer };
    CHECK(rl_orbis_write(pointer, (uint32_t[]){ (uint32_t)last_row, 0 }, 8));
    global_span_case(p, &d, &t, packed, abi, NULL, 1, last_row, 16);
    t.global_rows = 2;
    global_span_case(p, &d, &t, packed, abi, "NGG GLOBAL unreadable snapshot tail", 1, 0, 0);
    CHECK_EQ(rl_orbis_map_fixed(ROWS + RL_ORBIS_PAGE, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ), 0);
    rl_vm_block first = rl_vm_query(rl_orbis_vm(), last_row);
    rl_vm_block second = rl_vm_query(rl_orbis_vm(), last_row + 16);
    CHECK_EQ(first.addr + first.size, second.addr);
    CHECK(first.perm != second.perm);
    CHECK(rl_orbis_guest_accessible(last_row, 32, RL_VM_R));
    global_span_case(p, &d, &t, packed, abi, NULL, 1, last_row, 32);
    d.color[7].image = (rl_orbis_attachment){ .address = last_row + 16, .pitch = 4,
        .storage_rows = 1, .bytes_per_pixel = 4 };
    global_span_case(p, &d, &t, packed, abi, "NGG GLOBAL snapshot overlaps color", 1, 0, 0);
    d.depth.image = d.color[7].image;
    d.depth.test = true;
    d.color[7].image = (rl_orbis_attachment){ 0 };
    global_span_case(p, &d, &t, packed, abi, "NGG GLOBAL snapshot overlaps depth", 1, 0, 0);
    d.depth.image = (rl_orbis_attachment){ 0 };
    d.depth.test = false;
    CHECK_EQ(rl_orbis_protect(second.addr, second.size, 0), 0);
    rl_vm_block protected = rl_vm_query(rl_orbis_vm(), second.addr);
    CHECK(protected.tag && !(protected.perm & RL_VM_R));
    CHECK(!rl_orbis_guest_accessible(last_row, 32, RL_VM_R));
    global_span_case(p, &d, &t, packed, abi, "NGG GLOBAL unreadable snapshot tail", 1, 0, 0);
    CHECK(rl_orbis_write(pointer, (uint32_t[]){ (uint32_t)second.addr, 0 }, 8));
    global_span_case(p, &d, &t, packed, abi, "NGG GLOBAL unreadable snapshot start", 1, 0, 0);
    CHECK(rl_orbis_write(pointer, (uint32_t[]){ 0xfffffff0u, 0xffffu }, 8));
    global_span_case(p, &d, &t, packed, abi, "NGG GLOBAL snapshot address or alignment", 1, 0, 0);
    CHECK(rl_orbis_write(pointer, (uint32_t[]){ ROWS, 0 }, 8));
    t.global_stride = 6;
    t.global_rows = 3;
    global_span_case(p, &d, &t, packed, abi, "NGG GLOBAL index attribute must be unsigned byte", 0, 0, 0);
    packed[0] = ROOT;
    packed[1] = 8 << 16;
    packed[2] = 3;
    packed[3] = (60u << 12) | 0xFAD;
    packed[5] = 4;
    CHECK(rl_orbis_write(ROOT, (uint32_t[]){ 0, 0x200, 0, 0xFF00, 0, 0x100 }, 24));
    global_span_case(p, &d, &t, packed, abi, NULL, 4, ROWS, 240);
    packed[2] = 2;
    global_span_case(p, &d, &t, packed, abi, "NGG GLOBAL index record", 0, 0, 0);
    packed[2] = 3;
    CHECK(rl_orbis_write(ROOT + 20, (uint32_t[]){ 0xFF00 }, 4));
    global_span_case(p, &d, &t, packed, abi, "NGG GLOBAL row outside snapshot", 1, 0, 0);
    packed[4] = 1;
    global_span_case(p, &d, &t, packed, abi, NULL, 2, ROWS, 240);
    t.global_index = 1;
    global_span_case(p, &d, &t, packed, abi, NULL, 1, ROWS, 240);
    t.global_rows = 1012;
    global_span_case(p, &d, &t, packed, abi, NULL, 1, ROWS, 16384);
    t.global_rows = 1013;
    global_span_case(p, &d, &t, packed, abi, "NGG GLOBAL row outside snapshot", 0, 0, 0);
    t.global_rows = 1025;
    global_span_case(p, &d, &t, packed, abi, "NGG GLOBAL snapshot rows 1025 exceed 1024", 0, 0, 0);
    t.global_rows = 3;
    t.global_index = 2;
    global_span_case(p, &d, &t, packed, abi, NULL, 1, ROWS, 48);
    d.instances = 2;
    global_span_case(p, &d, &t, packed, abi, "NGG GLOBAL snapshot instance count", 0, 0, 0);
    d.instances = 1;
    t.global_index = 3;
    global_span_case(p, &d, &t, packed, abi, "NGG GLOBAL snapshot index source", 0, 0, 0);
    t.global_index = 0;
    t.global_stride = 65;
    global_span_case(p, &d, &t, packed, abi, "NGG GLOBAL snapshot stride", 0, 0, 0);
    t.global_stride = 0;
    t.global_rows = 1024;
    packed[3] = RGBA8_UNORM | 0xFAC;
    t.global_channel = 3;
    global_span_case(p, &d, &t, packed, abi, NULL, 1, ROWS, 16384);

    const struct { uint32_t *field, value; const char *reason; } bad[] = {
        { &t.version, 2, "indexed version 3" }, { &t.version, 4, "indexed version 3" },
        { &t.indexed, 0, "indexed version 3" }, { &t.indexed, 2, "indexed version 3" },
        { &t.count, 0, "snapshot table count" }, { &t.count, 5, "snapshot table count" },
        { &t.global_slot, 1, "snapshot slot" }, { &t.global_channel, 4, "snapshot channel" },
        { &t.global_rows, 0, "snapshot empty" }, { &t.global_rows, 4097, "snapshot rows 4097 exceed 4096" },
        { &t.global_rows, UINT32_MAX, "exceed 4096" },
    };
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) {
        uint32_t saved = *bad[i].field;
        *bad[i].field = bad[i].value;
        global_span_case(p, &d, &t, packed, abi, bad[i].reason, 0, 0, 0);
        *bad[i].field = saved;
    }
    p->ordered_memory = false;
    global_span_case(p, &d, &t, packed, abi, "NGG GLOBAL snapshot requires ordered memory", 0, 0, 0);
    p->ordered_memory = true;
    packed[3] ^= 1u << 12;
    global_span_case(p, &d, &t, packed, abi, format, 0, 0, 0);
    packed[3] = RGBA8_UNORM | (0xFAC & ~(7u << 9)) | (2u << 9);
    global_span_case(p, &d, &t, packed, abi, format, 0, 0, 0);
    packed[3] = RGBA8_UNORM | 0xFAC;

    abi[2] = (uint32_t)pointer - 16;
    t.global_pointer_offset = 16;
    global_span_case(p, &d, &t, packed, abi, NULL, 1, ROWS, 16384);
    t.global_pointer_offset = 24;
    global_span_case(p, &d, &t, packed, abi, "NGG GLOBAL pointer requires one readable block", 0, 0, 0);
    t.global_pointer_offset = 1u << 20;
    global_span_case(p, &d, &t, packed, abi, "NGG GLOBAL pointer address or alignment", 0, 0, 0);
    t.global_pointer_offset = 0;
    abi[2] = (uint32_t)pointer - 4;
    global_span_case(p, &d, &t, packed, abi, "NGG GLOBAL pointer address or alignment", 0, 0, 0);
    abi[2] = (uint32_t)pointer + 8;
    global_span_case(p, &d, &t, packed, abi, "NGG GLOBAL pointer requires one readable block", 0, 0, 0);
    abi[2] = (uint32_t)pointer;
    t.global_rows = 1;
    CHECK(rl_orbis_write(pointer, (uint32_t[]){ (uint32_t)last_row - 4, 0 }, 8));
    global_span_case(p, &d, &t, packed, abi, "NGG GLOBAL snapshot address or alignment", 1, 0, 0);
    CHECK(rl_orbis_write(pointer, (uint32_t[]){ (uint32_t)last_row, 0 }, 8));

    for (unsigned depth = 0; depth < 2; depth++) {
        rl_orbis_attachment *target = depth ? &d.depth.image : &d.color[7].image;
        d.depth.test = depth != 0;
        *target = (rl_orbis_attachment){ .pitch = 4, .storage_rows = 1, .bytes_per_pixel = 4 };
        target->address = pointer + 8;
        global_span_case(p, &d, &t, packed, abi, NULL, 1, last_row, 16);
        target->address -= 4;
        global_span_case(p, &d, &t, packed, abi,
                         depth ? "indirect descriptor overlaps depth" : "indirect descriptor overlaps color", 0, 0, 0);
        target->address = last_row + 16;
        global_span_case(p, &d, &t, packed, abi, NULL, 1, last_row, 16);
        target->address -= 4;
        global_span_case(p, &d, &t, packed, abi,
                         depth ? "NGG GLOBAL snapshot overlaps depth" : "NGG GLOBAL snapshot overlaps color", 1, 0, 0);
        *target = (rl_orbis_attachment){ 0 };
    }
    rl_orbis_pm4_free(p);
}

TEST(orbis_graphics_exact_discard_runtime)
{
    const uint32_t code[] = { 1, 2 }, vs[] = { 3, 4 }, module[] = { 0x07230203, 0x10000, 0, 1, 0 };
    rl_orbis_graphics rows[] = {
        { code, module, sizeof code, sizeof module, 1, 0, 0xc0000, 0, 9, 64,
          .requirements = RL_ORBIS_PS_DISCARD | RL_ORBIS_PS_NO_LIVE_INPUTS },
        { vs, module, sizeof vs, sizeof module, 3, 0, 0, 0, 0, 32, .source = 0 },
    };
    const rl_orbis_program program = { .gfx10 = true, .graphics = rows, .graphics_count = 2 };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){0});
    CHECK(p != NULL);
    p->read = read_code;
    memcpy(image, code, sizeof code);
    memcpy(image + 64, vs, sizeof vs);
    set(p, 0x2C08, 0x100);
    set(p, 0x2C0A, 0xc0000);
    set(p, 0x2C0B, 0);
    set(p, 0x2C48, 0x101);
    set(p, 0xA1C5, 9);
    set(p, 0xA2D5, 1u << 23);
    const unsigned state[] = { 0xA292, 0xA293, 0xA2F8, 0xA201, 0xA31D, 0xA200, 0xA2DC, 0xA019, 0xA212, 0xA191,
                               0xA1B3, 0xA1B4, 0xA1B6, 0xA1B8, 0xA1C4, 0xA000, 0xA010, 0xC263 };
    for (unsigned i = 0; i < sizeof state / sizeof *state; ++i)
        set(p, state[i], 0);
    set(p, 0xA203, 0x40);
    rl_orbis_graphics_pair pair;
    const char *reason = rl_orbis_graphics_select(&program, p, &pair);
    if (reason)
        fprintf(stderr, "discard catalog: %s\n", reason);
    CHECK(!reason && pair.pixel == &rows[0]);
    const rl_orbis_graphics saved = rows[0];
    const rl_orbis_pixel_load frozen = { .root = 1, .words = 2 };
    rows[0].requirements = RL_ORBIS_PS_NO_LIVE_INPUTS | RL_ORBIS_PS_DX10_CLAMP;
    rows[0].pixel_loads = &frozen;
    rows[0].pixel_load_count = 1;
    rows[0].user_sgprs = 2;
    rows[0].dx10_clamp_key = 1;
    rows[0].ps_input_addr = 2;
    rows[0].color_format = 4;
    set(p, 0x2C0B, 4);
    set(p, 0xA203, 0);
    set(p, 0xA1C5, 4);
    set(p, 0xA1B3, 2);
    set(p, 0xA1B4, 2);
    set(p, 0xA1B8, 1u << 24);
    CHECK(!rl_orbis_graphics_select(&program, p, &pair) && pair.pixel == rows);
    const struct { unsigned reg, value; } bad[] = {
        { 0xA1B3, 0 }, { 0xA1B4, 0 }, { 0xA1B8, 0 }, { 0xA1B8, 1 }, { 0xA1B6, 1 }, { 0xA1B6, 0x8000 },
    };
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) {
        uint32_t before = rl_orbis_pm4_reg(p, bad[i].reg);
        set(p, bad[i].reg, bad[i].value);
        CHECK(rl_orbis_graphics_select(&program, p, &pair) && !pair.pixel);
        set(p, bad[i].reg, before);
    }
    rows[0].ps_input_addr = 0x302;
    set(p, 0xA1B3, 0x302);
    set(p, 0xA1B4, 0x302);
    CHECK(rl_orbis_graphics_select(&program, p, &pair));
    rows[0] = saved;
    set(p, 0x2C0B, 0);
    set(p, 0xA203, 0x40);
    set(p, 0xA1C5, 9);
    set(p, 0xA1B3, 0);
    set(p, 0xA1B4, 0);
    set(p, 0xA1B8, 0);
    rows[1].requirements = RL_ORBIS_GS_PARAM0 | (2u << 8);
    set(p, 0xA1C3, 4);
    set(p, 0xA191, 1);
    reason = rl_orbis_graphics_select(&program, p, &pair);
    if (reason)
        fprintf(stderr, "no PS parameters with PARAM0 export: %s\n", reason);
    CHECK(reason && strstr(reason, "mismatched PARAM0 stages") && strstr(reason, "SPI_PS_INPUT_CNTL_0.OFFSET"));
    rows[1].requirements = 0;
    set(p, 0xA1C3, 0);
    set(p, 0xA191, 0);
    set(p, 0xA200, 6);
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    set(p, 0xA203, 0x50);
    reason = rl_orbis_graphics_select(&program, p, &pair);
    CHECK(reason && strstr(reason, "Z_ORDER"));
    set(p, 0xA203, 0x40);
    set(p, 0xA292, 1);
    reason = rl_orbis_graphics_select(&program, p, &pair);
    CHECK(reason && strstr(reason, "MSAA_ENABLE"));
    set(p, 0xA292, 0);
    rows[0].requirements |= RL_ORBIS_PS_TEXTURE | RL_ORBIS_PS_COMBINED_SAMPLER;
    rows[0].user_sgprs = 8;
    set(p, 0x2C0B, 16);
    reason = rl_orbis_graphics_select(&program, p, &pair);
    if (reason)
        fprintf(stderr, "discard IMAGE_LOAD catalog: %s\n", reason);
    CHECK(!reason && pair.pixel == &rows[0]);
    rl_orbis_pm4_free(p);
}

TEST(orbis_graphics_exact_variants)
{
    const uint32_t code[] = { 1, 2 }, vs[] = { 3, 4 }, module[] = { 0x07230203, 0x10000, 0, 1, 0 };
    rl_orbis_graphics catalog[] = {
        { code, module, sizeof code, sizeof module, 1, 4, 0x8F0000, 17, 9, 64, .source = 0 },
        { vs, module, sizeof vs, sizeof module, 3, 0, 0, 0, 0, 32, .source = 0 },
        { 0 },
    };
    rl_orbis_program program = { .gfx10 = true, .graphics = catalog, .graphics_count = 2 };
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    CHECK(p != NULL);
    p->read = read_code;
    memcpy(image, code, sizeof code);
    memcpy(image + 64, vs, sizeof vs);
    set(p, 0x2C08, 0x100);
    set(p, 0x2C0A, 0x8F0001);
    set(p, 0x2C0B, 8);
    set(p, 0x2C48, 0x101);
    set(p, 0xA1B3, 17);
    set(p, 0xA1B4, 17);
    set(p, 0xA1C5, 9);
    set(p, 0xA2D5, 1u << 23);
    rl_orbis_graphics_pair pair;
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    CHECK(pair.pixel == catalog && pair.vertex == catalog + 1);
    catalog[1].requirements = RL_ORBIS_GS_PARAM0 | RL_ORBIS_GS_PARAM0_ZW | RL_ORBIS_VS_PARAM1 | 0x4000u | (5u << 8);
    catalog[0].requirements = RL_ORBIS_PS_PERSP_PARAM0 | RL_ORBIS_PS_PARAM1 | (4u << 19) | (3u << 24);
    catalog[0].ps_input_addr = 0x302;
    set(p, 0xA1B3, 0x302);
    set(p, 0xA1B4, 0x302);
    set(p, 0xA1B6, 4);
    set(p, 0xA1C3, 4);
    set(p, 0xA1B1, 6);
    for (unsigned i = 0; i < 4; ++i)
        set(p, 0xA191 + i, i);
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    for (unsigned i = 0; i < 4; ++i) {
        set(p, 0xA191 + i, i ^ 1);
        CHECK(rl_orbis_graphics_select(&program, p, &pair));
        set(p, 0xA191 + i, i);
    }
    catalog[1].requirements &= ~0x4000u;
    CHECK(rl_orbis_graphics_select(&program, p, &pair));
    catalog[1].requirements = catalog[0].requirements = 0;
    catalog[0].ps_input_addr = 17;
    set(p, 0xA1B3, 17);
    set(p, 0xA1B4, 17);
    set(p, 0xA1B6, 0);
    set(p, 0xA1C3, 0);
    set(p, 0xA1B1, 0);
    for (unsigned i = 0; i < 4; ++i)
        set(p, 0xA191 + i, 0);
    set(p, 0x2C0B, 6);
    const char *reason = rl_orbis_graphics_select(&program, p, &pair);
    CHECK(reason && !strstr(reason, "fnv1a64") && !strstr(reason, " at 0x") && strstr(reason, "pixel") && strstr(reason, "USER_SGPR"));
    set(p, 0xA1C4, 1);
    set(p, 0xA2E5, 1);
    reason = rl_orbis_graphics_select(&program, p, &pair);
    CHECK(reason && strstr(reason, "SPI_SHADER_Z_FORMAT") && strstr(reason, "VGT_STRMOUT_CONFIG") && strstr(reason, "USER_SGPR"));
    set(p, 0xA1C4, 0);
    set(p, 0xA2E5, 0);
    set(p, 0x2C0B, 8);
    image[1]++;
    CHECK(strstr(rl_orbis_graphics_select(&program, p, &pair), "pixel") != NULL);
    image[1]--;
    catalog[2] = catalog[0];
    program.graphics_count++;
    CHECK(strstr(rl_orbis_graphics_select(&program, p, &pair), "ambiguous") != NULL);
    program.graphics_count--;
    const unsigned regs[] = { 0x2C09, 0x2C0A, 0x2C0B, 0xA1B3, 0xA1B4, 0xA1B6, 0xA1C4, 0xA1C5, 0xA2D5, 0xA2E5, 0x2C48 };
    const unsigned bits[] = { 8, 12, 27, 1, 1, 15, 0, 1, 23, 0, 1 };
    for (size_t i = 0; i < sizeof regs / sizeof *regs; i++) {
        uint32_t value = rl_orbis_pm4_reg(p, regs[i]);
        set(p, regs[i], value ^ (1u << bits[i]));
        CHECK(rl_orbis_graphics_select(&program, p, &pair) != NULL);
        set(p, regs[i], value);
    }
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    const uint32_t bundle[] = { 5, 0x07230203, 0x10000, 0, 1, 0, 0x07230203, 0x10000, 0, 1, 0 };
    catalog[1].spv = bundle;
    catalog[1].spv_bytes = sizeof bundle;
    catalog[1].requirements = 16;
    set(p, 0xA1B1, 0x80);
    set(p, 0xA1C3, 4);
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    catalog[1].requirements = 16 | (1u << 8);
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    set(p, 0xA1B1, 0);
    CHECK(strstr(rl_orbis_graphics_select(&program, p, &pair), "SPI_VS_OUT_CONFIG"));
    set(p, 0xA1B1, 0x80);
    catalog[1].requirements = 16 | (34u << 8);
    CHECK(strstr(rl_orbis_graphics_select(&program, p, &pair), "unsupported VS requirements"));
    catalog[1].requirements = 16;
    catalog[1].spv_bytes -= 4;
    reason = rl_orbis_graphics_select(&program, p, &pair);
    CHECK(reason && strstr(reason, "invalid AOT module"));
    catalog[1].spv_bytes = sizeof bundle;
    const unsigned vs_regs[] = { 0xA1B1, 0xA1C3, 0xA207, 0x2C4B, 0xC24A, 0xC25A, 0xA102 };
    for (unsigned i = 0; i < sizeof vs_regs / sizeof *vs_regs; i++) {
        uint32_t value = rl_orbis_pm4_reg(p, vs_regs[i]);
        set(p, vs_regs[i], value ^ 1);
        CHECK(rl_orbis_graphics_select(&program, p, &pair));
        set(p, vs_regs[i], value);
    }
    catalog[1].spv = module;
    catalog[1].spv_bytes = sizeof module;
    catalog[1].requirements = 0;
    catalog[1].stage = 2;
    set(p, 0x2CC8, 0x101);
    uint32_t passthrough = (1u << 25) | (1u << 22) | (1u << 13) | (2u << 3);
    set(p, 0xA2D5, passthrough);
    set(p, 0xA1B1, 0x80);
    set(p, 0xA1C3, 0x44);
    set(p, 0xA1C2, 1);
    set(p, 0xA207, (1u << 18) | (1u << 21) | (1u << 24));
    set(p, 0xA2D3, 1);
    set(p, 0xA1FF, 3);
    set(p, 0xC25B, 1 | (3 << 9));
    set(p, 0x2C8A, 3u << 29);
    set(p, 0x2C8B, 3u << 16);
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    CHECK(pair.vertex == catalog + 1);
    const struct { unsigned reg, bit; const char *field; } invalid[] = {
        { 0xA1B1, 7, "SPI_VS_OUT_CONFIG" }, { 0xA1C3, 5, "SPI_SHADER_POS_FORMAT" },
        { 0xA1C2, 1, "SPI_SHADER_IDX_FORMAT" }, { 0xA207, 1, "CLIP_DIST" }, { 0xA207, 8, "CULL_DIST" },
        { 0xA207, 19, "USE_VTX_VIEWPORT_INDX" }, { 0xA207, 18, "USE_VTX_RENDER_TARGET_INDX" },
        { 0xA207, 20, "USE_VTX_KILL_FLAG" }, { 0xA207, 24, "VS_OUT_MISC_SIDE_BUS_ENA" },
        { 0xA2D3, 1, "GE_NGG_SUBGRP_CNTL" }, { 0xA2E4, 0, "VGT_GS_INSTANCE_CNT" },
        { 0x2C8A, 29, "GS_VGPR_COMP_CNT" }, { 0x2C8B, 16, "ES_VGPR_COMP_CNT" }, { 0x2C8B, 0, "SCRATCH_EN" },
        { 0xA2E5, 0, "VGT_STRMOUT_CONFIG" },
        { 0xA1FF, 0, "GE_MAX_OUTPUT_PER_SUBGROUP" }, { 0xC25B, 0, "PRIM_GRP_SIZE" },
        { 0xC25B, 9, "VERT_GRP_SIZE" }, { 0xA210, 0, "PA_STEREO_CNTL" },
        { 0xC25F, 0, "GE_STEREO_CNTL" }, { 0xC262, 0, "GE_USER_VGPR_EN" },
        { 0xC25A, 0, "VGT_INSTANCE_BASE_ID" }, { 0xC24A, 0, "GE_INDX_OFFSET" }, { 0xA102, 0, "VGT_INDX_OFFSET" },
    };
    for (size_t i = 0; i < sizeof invalid / sizeof *invalid; i++) {
        unsigned reg = invalid[i].reg, value = rl_orbis_pm4_reg(p, reg);
        set(p, reg, value ^ (1u << invalid[i].bit));
        reason = rl_orbis_graphics_select(&program, p, &pair);
        CHECK(reason && strstr(reason, invalid[i].field) && !pair.vertex && !pair.pixel);
        set(p, reg, value);
    }
    set(p, 0xA2D5, passthrough & ~0x10u);
    program.gfx10 = false;
    reason = rl_orbis_graphics_select(&program, p, &pair);
    CHECK(reason && strstr(reason, "not a GFX10 draw") && !pair.vertex && !pair.pixel);
    program.gfx10 = true;
    reason = rl_orbis_graphics_select(&program, p, &pair);
    CHECK(reason && strstr(reason, "VGT_SHADER_STAGES_EN=0x02402000 ES_EN=0") && !pair.vertex && !pair.pixel);
    const unsigned forbidden[] = { 0, 2, 3, 4, 5, 13, 19, 20, 25, 26 };
    for (size_t i = 0; i < sizeof forbidden / sizeof *forbidden; i++) {
        set(p, 0xA2D5, passthrough ^ (1u << forbidden[i]));
        reason = rl_orbis_graphics_select(&program, p, &pair);
        CHECK(reason && strstr(reason, "VGT_SHADER_STAGES_EN") && !pair.vertex && !pair.pixel);
    }
    set(p, 0xA2D5, passthrough);
    set(p, 0xA207, 0);
    set(p, 0xA1B1, 0);
    set(p, 0xA1C3, 4);
    set(p, 0xA1B6, 1);
    set(p, 0xA1B3, 2);
    set(p, 0xA1B4, 2);
    set(p, 0x2C0A, 0xC0000);
    catalog[0].rsrc1_mode = 0xC0000;
    catalog[0].ps_input_addr = 2;
    catalog[1].requirements = RL_ORBIS_GS_VERTEX_PASSTHROUGH | RL_ORBIS_GS_PARAM0;
    catalog[0].requirements = RL_ORBIS_PS_PERSP_PARAM0 | RL_ORBIS_PS_GUARDED_JOIN |
                              RL_ORBIS_PS_TEXTURE | RL_ORBIS_PS_COMBINED_SAMPLER | RL_ORBIS_PS_INDIRECT;
    catalog[0].color_format = 4;
    set(p, 0xA1C5, 4);
    catalog[0].user_sgprs = 4;
    set(p, 0x2C0B, 8);
    set(p, 0xC263, 0);
    for (unsigned z = 0; z < 2; z++) {
        catalog[0].ps_input_addr = z ? 0x402 : 0x302;
        set(p, 0xA1B3, catalog[0].ps_input_addr);
        set(p, 0xA1B4, catalog[0].ps_input_addr);
        set(p, 0xA205, 0x1000248);
        reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
        if (reason)
            fprintf(stderr, "position fill: %s\n", reason);
        CHECK(!reason && pair.pixel == catalog);
        for (unsigned state = 0; state < 8; state++) {
            set(p, 0xA205, 0x1000248 | state);
            CHECK(!rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair));
        }
        set(p, 0xA205, 0x120);
        CHECK(!rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLE_STRIP, &pair));
        set(p, 0xA205, 0x1000128);
        reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
        CHECK(reason && strstr(reason, "PS position wireframe"));
        set(p, 0xA205, 0x1000148);
        reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
        CHECK(reason && strstr(reason, "POLY_MODE"));
        set(p, 0xA205, 0x1001A48);
        set(p, 0xA200, 2);
        set(p, 0xA010, 3);
        if (!z) {
            reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
            CHECK(reason && strstr(reason, "POLY_OFFSET unwritten"));
        }
        set(p, 0xA2DE, 0x1E9);
        set(p, 0xA2DF, 0);
        for (unsigned depth = 0; depth < 2; depth++) {
            set(p, 0xA200, depth << 1);
            for (unsigned bias = 0; bias < 2; bias++) {
                for (unsigned face = 0; face < 2; face++) {
                    set(p, 0xA2E0 + face * 2, bias ? 0x41800000 : 0);
                    set(p, 0xA2E1 + face * 2, bias ? 0xC1000000 : 0);
                }
                reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
                if (z && bias)
                    CHECK(reason && strstr(reason, "POS_Z depth bias"));
                else
                    CHECK(!reason && pair.pixel == catalog);
            }
        }
    }
    const struct { unsigned reg, value; const char *name; } offsets[] = {
        { 0xA205, 0x800, "POLY_OFFSET face" }, { 0xA205, 0x3800, "POLY_OFFSET_PARA" },
        { 0xA2E2, 0, "POLY_OFFSET face" }, { 0xA2E3, 0, "POLY_OFFSET face" },
        { 0xA2DE, 0, "POLY_OFFSET_DB_FMT_CNTL" }, { 0xA2DF, 0x3F800000, "POLY_OFFSET_CLAMP" },
        { 0xA010, 1, "POLY_OFFSET requires D32" },
    };
    catalog[0].ps_input_addr = 0x302;
    set(p, 0xA1B3, 0x302);
    set(p, 0xA1B4, 0x302);
    for (unsigned i = 0; i < sizeof offsets / sizeof *offsets; i++) {
        uint32_t old = rl_orbis_pm4_reg(p, offsets[i].reg);
        set(p, offsets[i].reg, offsets[i].value);
        reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
        CHECK(reason && strstr(reason, offsets[i].name));
        set(p, offsets[i].reg, old);
    }
    p->written[RL_PM4_CONTEXT][0x2DF] = 0;
    reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
    CHECK(reason && strstr(reason, "unwritten PA_SU_POLY_OFFSET_CLAMP"));
    set(p, 0xA2DF, 0);
    set(p, 0xA2E0, 0x7F800000);
    set(p, 0xA2E2, 0x7F800000);
    reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
    CHECK(reason && strstr(reason, "nonfinite PA_SU_POLY_OFFSET"));
    set(p, 0xA205, 0);
    set(p, 0xA200, 0);
    set(p, 0xA010, 0);
    catalog[0].ps_input_addr = 2;
    set(p, 0xA1B3, 2);
    set(p, 0xA1B4, 2);
    for (unsigned users = 0; users <= 33; users++) {
        catalog[0].user_sgprs = users;
        unsigned rsrc2 = ((users & 31u) << 1) | ((users & 32u) << 22);
        set(p, 0x2C0B, rsrc2);
        reason = rl_orbis_graphics_select(&program, p, &pair);
        if (users >= 2 && users <= 32) {
            CHECK(!reason && pair.pixel == catalog);
            set(p, 0x2C0B, rsrc2 ^ 2u);
            reason = rl_orbis_graphics_select(&program, p, &pair);
            CHECK(reason && strstr(reason, "USER_SGPR") && !pair.pixel);
        } else {
            CHECK(reason && strstr(reason, "USER_SGPR") && !pair.pixel);
        }
    }
    catalog[0].user_sgprs = 4;
    catalog[0].color_format = 9;
    set(p, 0x2C0B, 8);
    set(p, 0xA1C5, 9);
    catalog[0].requirements = RL_ORBIS_PS_PERSP_PARAM0 | RL_ORBIS_PS_QUAD_CONTROL;
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    program.graphics_count = 3;
    catalog[0].requirements = RL_ORBIS_PS_PERSP_PARAM0 | (1u << 19);
    catalog[2] = catalog[0];
    catalog[2].requirements = RL_ORBIS_PS_PERSP_PARAM0 | (2u << 19);
    for (unsigned count = 1; count <= 2; count++) {
        set(p, 0xA1B6, count);
        CHECK(!rl_orbis_graphics_select(&program, p, &pair) && pair.pixel == &catalog[count == 1 ? 0 : 2]);
    }
    set(p, 0xA1B6, 3);
    reason = rl_orbis_graphics_select(&program, p, &pair);
    CHECK(reason && strstr(reason, "SPI_PS_IN_CONTROL") && !pair.pixel);
    set(p, 0xA1B6, 1);
    catalog[2] = catalog[0];
    catalog[2].source = 0xabcde;
    catalog[2].spv = (const uint32_t[]){ 0x07230203, 0x10000, 0, 2, 0 };
    reason = rl_orbis_graphics_select(&program, p, &pair);
    CHECK(reason && strstr(reason, "ambiguous AOT shader: pixel") && strstr(reason, "spv") && !strstr(reason, "abcde"));
    catalog[2] = catalog[1];
    catalog[2].requirements |= 1u << 8;
    for (unsigned extra = 0; extra < 2; extra++) {
        set(p, 0xA1B1, 2 * extra);
        CHECK(!rl_orbis_graphics_select(&program, p, &pair) && pair.vertex == &catalog[1 + extra]);
    }
    set(p, 0xA1B1, 0);
    catalog[2] = catalog[1];
    reason = rl_orbis_graphics_select(&program, p, &pair);
    CHECK(reason && strstr(reason, "ambiguous AOT shader: NGG"));
    catalog[2].ngg_wide[0] = 1;
    reason = rl_orbis_graphics_select(&program, p, &pair);
    CHECK(reason && strstr(reason, "ambiguous AOT shader: NGG") && strstr(reason, "NGG X8") && !pair.vertex);
    catalog[2].ngg_wide[0] = 0;
    catalog[2].param_channels[0] = 3;
    reason = rl_orbis_graphics_select(&program, p, &pair);
    CHECK(reason && strstr(reason, "ambiguous AOT shader: NGG") && strstr(reason, "param_channels") && !pair.vertex);
    program.graphics_count = 2;
    catalog[0].requirements = RL_ORBIS_PS_PERSP_PARAM0 | RL_ORBIS_PS_QUAD_CONTROL;
    const rl_orbis_pm4_packet rect_packet = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    const rl_orbis_pm4_draw rect = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .instances = 1, .count = 3,
                                    .primitive = RL_ORBIS_PRIM_RECTANGLES, .color[0].format = RL_ORBIS_RGBA8 };
    set(p, 0xA29B, 3);
    for (unsigned i = 0; i < 2; i++) {
        image[64 * i] ^= 1;
        p->error[0] = p->detail[0] = 0;
        CHECK(!rl_orbis_draw_catalog(&program, p, &rect_packet, &rect));
        CHECK(strstr(p->error, i ? "no AOT code match: NGG" : "no AOT code match: pixel"));
        image[64 * i] ^= 1;
    }
    const struct { unsigned bit; const char *name; } outputs[] = {
        { 0, "CLIP_DIST_ENA" }, { 8, "CULL_DIST_ENA" }, { 16, "USE_VTX_POINT_SIZE" },
        { 18, "USE_VTX_RENDER_TARGET_INDX" }, { 19, "USE_VTX_VIEWPORT_INDX" },
    };
    for (unsigned i = 0; i < sizeof outputs / sizeof *outputs; i++) {
        set(p, 0xA207, 1u << outputs[i].bit);
        p->error[0] = p->detail[0] = 0;
        CHECK(!rl_orbis_draw_catalog(&program, p, &rect_packet, &rect));
        CHECK(strstr(p->error, outputs[i].name));
    }
    p->error[0] = p->detail[0] = 0;
    set(p, 0xA207, 0);
    catalog[1].requirements |= 1u << 8;
    catalog[0].requirements = RL_ORBIS_PS_PERSP_PARAM0 | (2u << 19);
    set(p, 0xA1B1, 2);
    set(p, 0xA1B6, 2);
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    catalog[0].requirements |= RL_ORBIS_PS_PARAM1;
    CHECK(!rl_orbis_draw_catalog(&program, p, &rect_packet, &rect));
    CHECK(strstr(p->error, "PARAM1 missing"));
    p->error[0] = p->detail[0] = 0;
    catalog[1].requirements &= ~(1u << 8);
    catalog[0].requirements = RL_ORBIS_PS_PERSP_PARAM0 | RL_ORBIS_PS_QUAD_CONTROL;
    set(p, 0xA1B1, 0);
    set(p, 0xA1B6, 1);
    set(p, 0xA29B, 0);
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    for (uint32_t bit = 1; bit; bit <<= 1) {
        if (bit == RL_ORBIS_PS_QUAD_CONTROL)
            continue;
        catalog[0].requirements ^= bit;
        reason = rl_orbis_graphics_select(&program, p, &pair);
        CHECK(reason && strstr(reason, "quad requirements"));
        catalog[0].requirements ^= bit;
    }
    set(p, 0x2C0A, 0x2C0000);
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    catalog[0].requirements |= RL_ORBIS_PS_DX10_CLAMP;
    catalog[0].rsrc1_mode = 0x2C0000;
    catalog[0].dx10_clamp_key = 2;
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    set(p, 0x2C0A, 0xC0000);
    CHECK(rl_orbis_graphics_select(&program, p, &pair));
    catalog[2] = catalog[0];
    catalog[2].rsrc1_mode = 0xC0000;
    catalog[2].dx10_clamp_key = 1;
    program.graphics_count++;
    CHECK(!rl_orbis_graphics_select(&program, p, &pair) && pair.pixel == catalog + 2);
    set(p, 0x2C0A, 0x2C0000);
    CHECK(!rl_orbis_graphics_select(&program, p, &pair) && pair.pixel == catalog);
    program.graphics_count--;
    for (unsigned bit = 0; bit < 2; bit++) {
        catalog[0].rsrc1_mode = 0xC0000 | (bit << 21);
        set(p, 0x2C0A, catalog[0].rsrc1_mode);
        catalog[0].dx10_clamp_key = 0;
        CHECK(rl_orbis_graphics_select(&program, p, &pair));
        catalog[0].dx10_clamp_key = 2 - bit;
        CHECK(rl_orbis_graphics_select(&program, p, &pair));
        catalog[0].dx10_clamp_key = 1 + bit;
        catalog[0].requirements ^= RL_ORBIS_PS_DX10_CLAMP;
        CHECK(rl_orbis_graphics_select(&program, p, &pair));
        catalog[0].requirements ^= RL_ORBIS_PS_DX10_CLAMP;
    }
    catalog[0].requirements ^= RL_ORBIS_PS_DX10_CLAMP;
    catalog[0].dx10_clamp_key = 0;
    catalog[0].rsrc1_mode = 0xC0000;
    set(p, 0x2C0A, 0xC0000);
    for (unsigned variant = 0; variant < 3; variant++) {
        bool joined = variant != 0;
        unsigned clamp = variant == 2, other_users = joined ? 1 : 6, other_color = joined ? 9 : 4;
        unsigned ieee = 0x8C0000 | (clamp << 21);
        if (joined) {
            catalog[0].requirements = 15634;
            catalog[0].user_sgprs = 6;
            catalog[0].color_format = 4;
            catalog[0].rsrc1_mode = 0xC0000 | (clamp << 21);
            set(p, 0x2C0B, 12);
            set(p, 0xA1C5, 4);
            set(p, 0x2C0A, catalog[0].rsrc1_mode);
            catalog[0].dx10_clamp_key = 2 - clamp;
            reason = rl_orbis_graphics_select(&program, p, &pair);
            CHECK(reason && strstr(reason, "DX10_CLAMP key"));
            catalog[0].dx10_clamp_key = 1 + clamp;
            set(p, 0x2C0B, 8);
            reason = rl_orbis_graphics_select(&program, p, &pair);
            CHECK(reason && strstr(reason, "USER_SGPR"));
            catalog[0].user_sgprs = 4;
            CHECK(!rl_orbis_graphics_select(&program, p, &pair) && pair.pixel == catalog);
            catalog[0].user_sgprs = 6;
            set(p, 0x2C0B, 12);
            for (uint32_t bit = 1; bit; bit <<= 1) {
                set(p, 0xA1B8, bit);
                reason = rl_orbis_graphics_select(&program, p, &pair);
                if (bit == (1u << 24))
                    CHECK(!reason);
                else
                    CHECK(reason && strstr(reason, "SPI_BARYC_CNTL"));
            }
            set(p, 0xA1B8, 1u << 24);
            for (uint32_t bit = 1; bit; bit <<= 1) {
                catalog[0].requirements ^= bit;
                reason = rl_orbis_graphics_select(&program, p, &pair);
                CHECK(reason && strstr(reason, "quad requirements"));
                catalog[0].requirements ^= bit;
            }
        }
        const struct { unsigned reg, value; uint32_t *field; unsigned key; const char *stop; } bad[] = {
            { 0x2C0B, other_users * 2, &catalog[0].user_sgprs, other_users, "quad USER_SGPR" },
            { 0x2C0A, ieee, &catalog[0].rsrc1_mode, ieee, "quad RSRC1_MODE" },
            { 0xA1B6, 0x8001, &catalog[0].wave_size, 32, "quad wave" },
            { 0xA1C5, other_color, &catalog[0].color_format, other_color, "quad SPI_SHADER_COL_FORMAT" },
            { 0xA1B3, 0, NULL, 0, "SPI_PS_INPUT_ENA" },
            { 0xA1B4, 0, &catalog[0].ps_input_addr, 0, "SPI_PS_INPUT_ENA" },
            { 0xA1B6, 2, NULL, 0, "SPI_PS_IN_CONTROL" },
            { 0xA191, 1, NULL, 0, "SPI_PS_INPUT_CNTL_0" },
            { 0xA191, 0, &catalog[1].requirements, RL_ORBIS_GS_PARAM0, "quad requirements" },
        };
        for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
            uint32_t previous = rl_orbis_pm4_reg(p, bad[i].reg);
            uint32_t *field = bad[i].field, key = field ? *field : 0;
            set(p, bad[i].reg, bad[i].value);
            if (field)
                *field = bad[i].key;
            reason = rl_orbis_graphics_select(&program, p, &pair);
            CHECK(reason && strstr(reason, bad[i].stop));
            if (field)
                *field = key;
            set(p, bad[i].reg, previous);
        }
        CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    }
    {
        rl_orbis_graphics before_ps = catalog[0], before_ngg = catalog[1];
        const rl_orbis_vertex_tables partial = { .version = 1, .count = 3 };
        catalog[1].tables = &partial;
        catalog[1].param_channels[0] = 1;
        memset(catalog[0].param_channels, 0, sizeof catalog[0].param_channels);
        reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
        CHECK(reason && strstr(reason, "missing pixel parameter channel proof"));
        catalog[0].param_channels[0] = 2;
        reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
        CHECK(reason && strstr(reason, "PARAM0 shader reads unexported components 0x2"));
        catalog[0].param_channels[0] = 1;
        CHECK(!rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair));
        reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_RECTANGLES, &pair);
        CHECK(reason && strstr(reason, "partial NGG PARAM0 requires triangles"));
        catalog[1].tables = before_ngg.tables;
        catalog[0].requirements |= RL_ORBIS_PS_PARAM0_ZW;
        catalog[0].param_channels[0] = 12;
        catalog[1].requirements |= RL_ORBIS_GS_PARAM0_ZW;
        catalog[1].param_channels[0] = 15;
        CHECK(!rl_orbis_graphics_select(&program, p, &pair) && !pair.use_param_spv);
        reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_RECTANGLES, &pair);
        CHECK(reason && strstr(reason, "dense NGG perspective parameters"));
        catalog[1].param_channels[0] = 7;
        reason = rl_orbis_graphics_select(&program, p, &pair);
        CHECK(reason && strstr(reason, "PARAM0 shader reads unexported components 0x8"));
        catalog[0].requirements |= RL_ORBIS_PS_PARAM1 | (3u << 19) | (2u << 24);
        catalog[1].requirements |= 2u << 8;
        catalog[0].param_channels[0] = 0x81C;
        catalog[1].param_channels[0] = 0x81F;
        set(p, 0xA1B1, 4);
        set(p, 0xA1B6, 3);
        set(p, 0xA192, 1);
        set(p, 0xA193, 2);
        reason = rl_orbis_graphics_select(&program, p, &pair);
        CHECK(reason && strstr(reason, "missing NGG parameter module"));
        catalog[1].param_spv = module;
        catalog[1].param_spv_bytes = sizeof module;
        CHECK(!rl_orbis_graphics_select(&program, p, &pair) && pair.use_param_spv);
        for (unsigned i = 0; i < 3; i++) {
            set(p, 0xA191 + i, i | 1024);
            reason = rl_orbis_graphics_select(&program, p, &pair);
            CHECK(reason && strstr(reason, "SPI_PS_INPUT_CNTL_"));
            set(p, 0xA191 + i, 32);
            reason = rl_orbis_graphics_select(&program, p, &pair);
            CHECK(reason && strstr(reason, "SPI_PS_INPUT_CNTL_"));
            set(p, 0xA191 + i, i);
        }
        catalog[1].param_channels[0] = 0x11F;
        reason = rl_orbis_graphics_select(&program, p, &pair);
        CHECK(reason && strstr(reason, "PARAM2 shader reads unexported components 0x8"));
        catalog[0].param_channels[0] = 0x80C;
        reason = rl_orbis_graphics_select(&program, p, &pair);
        CHECK(reason && strstr(reason, "sparse or missing parameter channels"));
        catalog[0] = before_ps;
        catalog[1] = before_ngg;
        set(p, 0xA1B1, 0);
        set(p, 0xA1B6, 1);
        set(p, 0xA192, 0);
        set(p, 0xA193, 0);
    }
    catalog[0].requirements = 256 | 2 | 16 | 1024 | 16384 | 4096 | 8192;
    catalog[0].ps_input_addr = 0x2002;
    set(p, 0xA1B3, 0x2002);
    set(p, 0xA1B4, 0x2002);
    reason = rl_orbis_graphics_select(&program, p, &pair);
    CHECK(reason && strstr(reason, "DB_VRS_OVERRIDE_CNTL") && !strstr(reason, "PA_SC_MODE_CNTL_0.MSAA_ENABLE"));
    const unsigned state[] = { 0xA292, 0xA293, 0xA2F8, 0xA201, 0xA31D, 0xA200, 0xA2DC, 0xA019, 0xA212, 0xA191,
                               0xA1C4, 0xA000, 0xC263 };
    for (unsigned i = 0; i < sizeof state / sizeof *state; i++)
        set(p, state[i], 0);
    rl_orbis_graphics original = catalog[0];
    catalog[0].requirements = 32768 | 256;
    catalog[0].ps_input_addr = 2;
    catalog[0].color_format = 9;
    catalog[0].dx10_clamp_key = 0;
    catalog[0].rsrc1_mode = 0xC0000;
    set(p, 0x2C0A, 0xC0000);
    set(p, 0xA1B3, 2);
    set(p, 0xA1B4, 2);
    set(p, 0xA1C5, 9);
    set(p, 0xA203, 0);
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    const unsigned restricted[] = { 0xA200, 0xA203, 0xA292, 0xA2F8 };
    for (unsigned i = 0; i < sizeof restricted / sizeof *restricted; i++) {
        set(p, restricted[i], 1);
        CHECK(rl_orbis_graphics_select(&program, p, &pair));
        set(p, restricted[i], 0);
    }
    uint32_t saved_vertex = catalog[1].requirements;
    catalog[1].requirements |= RL_ORBIS_GS_PARAM0_ZW;
    catalog[0].requirements = RL_ORBIS_PS_MULTIPLIER | RL_ORBIS_PS_PERSP_PARAM0 | RL_ORBIS_PS_PARAM0_ZW | RL_ORBIS_PS_DX10_CLAMP;
    catalog[0].color_format = 4;
    catalog[0].dx10_clamp_key = 1;
    set(p, 0xA1C5, 4);
    set(p, 0xA1B8, 0);
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    const struct { unsigned offset; uint32_t nondefault; const char *field; } held[] = {
        { 0x292, 1, "PA_SC_MODE_CNTL_0.MSAA_ENABLE" },
        { 0x293, 1u << 16, "PA_SC_MODE_CNTL_1.PS_ITER_SAMPLE" },
        { 0x2F8, 1u << 20, "PA_SC_AA_CONFIG.MSAA_EXPOSED_SAMPLES" },
        { 0x201, 1u << 27, "DB_EQAA.ENABLE_POSTZ_OVERRASTERIZATION" },
        { 0x31D, 1u << 15, "CB_COLOR0_ATTRIB.NUM_FRAGMENTS" },
        { 0x200, 1, "DB_DEPTH_CONTROL.STENCIL_ENABLE" },
        { 0x000, 1, "DB_RENDER_CONTROL" },
        { 0x203, 0x10, "DB_SHADER_CONTROL.Z_ORDER" },
        { 0x2DC, 1, "DB_ALPHA_TO_MASK.ALPHA_TO_MASK_ENABLE" },
        { 0x191, 1, "SPI_PS_INPUT_CNTL_0" },
        { 0x1B8, 1, "SPI_BARYC_CNTL" },
        { 0x1C4, 1, "SPI_SHADER_Z_FORMAT" },
    };
    for (unsigned i = 0; i < sizeof held / sizeof *held; ++i) {
        unsigned offset = held[i].offset;
        p->written[RL_PM4_CONTEXT][offset] = 0;
        CHECK(!rl_orbis_graphics_select(&program, p, &pair));
        CHECK(!p->written[RL_PM4_CONTEXT][offset]);
        p->regs[RL_PM4_CONTEXT][offset] = held[i].nondefault;
        reason = rl_orbis_graphics_select(&program, p, &pair);
        CHECK(reason && strstr(reason, held[i].field));
        set(p, 0xA000 + offset, 0);
    }
    set(p, 0xA203, 0x10);
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    set(p, 0xA200, 2);
    reason = rl_orbis_graphics_select(&program, p, &pair);
    CHECK(reason && strstr(reason, "DB_DEPTH_CONTROL.Z_ENABLE"));
    set(p, 0xA200, 0);
    p->written[RL_PM4_UCONFIG][0x263] = 0;
    reason = rl_orbis_graphics_select(&program, p, &pair);
    CHECK(reason && strstr(reason, "GE_VRS_RATE"));
    set(p, 0xA2A6, 0);
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    CHECK(!p->written[RL_PM4_UCONFIG][0x263]);
    for (unsigned bit = 0; bit < 32; bit++) {
        set(p, 0xA2A6, 1u << bit);
        reason = rl_orbis_graphics_select(&program, p, &pair);
        CHECK(reason && strstr(reason, "GE_VRS_RATE"));
    }
    set(p, 0xA2A6, 0);
    set(p, 0xC263, 1);
    reason = rl_orbis_graphics_select(&program, p, &pair);
    CHECK(reason && strstr(reason, "GE_VRS_RATE"));
    set(p, 0xC263, 0);
    p->written[RL_PM4_CONTEXT][0x2A6] = 0;
    const struct { uint32_t value; const char *field; } order[] = {
        { 0x20, "Z_ORDER" }, { 0x30, "Z_ORDER" }, { 0x11, "Z_EXPORT_ENABLE" }, { 0x50, "KILL_ENABLE" },
        { 0x210, "EXEC_ON_HIER_FAIL" }, { 0x410, "EXEC_ON_NOOP" }, { 0x1010, "DEPTH_BEFORE_SHADER" },
    };
    for (unsigned i = 0; i < sizeof order / sizeof *order; i++) {
        set(p, 0xA203, order[i].value);
        reason = rl_orbis_graphics_select(&program, p, &pair);
        CHECK(reason && strstr(reason, order[i].field));
    }
    set(p, 0xA203, 0);
    set(p, 0x2C0A, 0x2C0000);
    CHECK(rl_orbis_graphics_select(&program, p, &pair));
    catalog[0].dx10_clamp_key = 2;
    catalog[0].rsrc1_mode = 0x2C0000;
    set(p, 0xA1B8, 1u << 24);
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    set(p, 0xA1B3, 2 | (1u << 12));
    CHECK(rl_orbis_graphics_select(&program, p, &pair));
    set(p, 0xA1B3, 2);
    set(p, 0xA1B8, 1);
    CHECK(rl_orbis_graphics_select(&program, p, &pair));
    set(p, 0xA1B8, 0);
    catalog[0].dx10_clamp_key = 1;
    catalog[0].rsrc1_mode = 0xC0000;
    set(p, 0x2C0A, 0xC0000);
    catalog[1].requirements = saved_vertex;
    CHECK(rl_orbis_graphics_select(&program, p, &pair));
    catalog[0].color_format = 9;
    catalog[0].dx10_clamp_key = 0;
    set(p, 0xA1C5, 9);
    catalog[0].requirements = 65536 | 256;
    set(p, 0xA1B8, 0);
    catalog[0].user_sgprs = 4;
    set(p, 0x2C0B, 8);
    CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    for (unsigned i = 0; i < sizeof restricted / sizeof *restricted; i++) {
        set(p, restricted[i], 1);
        CHECK(rl_orbis_graphics_select(&program, p, &pair));
        set(p, restricted[i], 0);
    }
    set(p, 0xA1B8, 1u << 24);
    set(p, 0x2C0B, original.user_sgprs * 2);
    catalog[0] = original;
    set(p, 0xA1B3, 0x2002);
    set(p, 0xA1B4, 0x2002);
    set(p, 0xA1C5, 4);
    set(p, 0xA203, 0x40);
    for (unsigned clamp = 0; clamp < 2; clamp++) {
        catalog[0].rsrc1_mode = 0xC0000 | (clamp << 21);
        set(p, 0x2C0A, catalog[0].rsrc1_mode);
        catalog[0].dx10_clamp_key = 2 - clamp;
        reason = rl_orbis_graphics_select(&program, p, &pair);
        CHECK(reason && strstr(reason, "DX10_CLAMP key"));
        catalog[0].dx10_clamp_key = 1 + clamp;
        CHECK(!rl_orbis_graphics_select(&program, p, &pair));
        catalog[0].ps_input_addr = 2;
        set(p, 0xA1B3, 2);
        set(p, 0xA1B4, 2);
        reason = rl_orbis_graphics_select(&program, p, &pair);
        CHECK(reason && strstr(reason, "PARAM0 SPI_PS_INPUT_ADDR") && !pair.pixel);
        catalog[0].ps_input_addr = 0x2002;
        set(p, 0xA1B3, 0x2002);
        set(p, 0xA1B4, 0x2002);
        const struct { unsigned count, encoded; const char *stop; } discard_counts[] = {
            { 1, 2, "quad USER_SGPR" }, { 2, 4, NULL }, { 12, 24, NULL },
            { 32, 1u << 27, NULL }, { 33, (1u << 27) | 2, "USER_SGPR overflow" },
        };
        for (unsigned i = 0; i < sizeof discard_counts / sizeof *discard_counts; i++) {
            set(p, 0x2C0B, discard_counts[i].encoded);
            reason = rl_orbis_graphics_select(&program, p, &pair);
            CHECK(reason && strstr(reason, "USER_SGPR"));
            catalog[0].user_sgprs = discard_counts[i].count;
            reason = rl_orbis_graphics_select(&program, p, &pair);
            if (discard_counts[i].stop)
                CHECK(reason && strstr(reason, discard_counts[i].stop));
            else
                CHECK(!reason);
            catalog[0].user_sgprs = 6;
        }
        set(p, 0x2C0B, 12);
        for (uint32_t bit = 1; bit; bit <<= 1) {
            catalog[0].requirements ^= bit;
            reason = rl_orbis_graphics_select(&program, p, &pair);
            CHECK(reason && strstr(reason, "requirements"));
            catalog[0].requirements ^= bit;
        }
    }
    set(p, 0xC25B, 1 | (32 << 9));
    set(p, 0xA1FF, 32);
    set(p, 0xA291, 32 | (1 << 11) | (1 << 22));
    set(p, 0xA08F, 15);
    set(p, 0x2C0C, 0x20000);
    set(p, 0x2C0D, 0);
    const rl_orbis_indirect recipe = { .version = 1, .guard = 3, .image.words = 8, .sampler.words = 4 };
    program.indirect = &recipe;
    program.indirect_count = 1;
    p->ordered_memory = true;
    const rl_orbis_pm4_packet packet = { .opcode = RL_PM4_DRAW_INDEX_AUTO };
    const rl_orbis_pm4_draw draw = { .opcode = RL_PM4_DRAW_INDEX_AUTO, .instances = 1, .count = 3,
                                     .primitive = RL_ORBIS_PRIM_TRIANGLES, .color[0].format = RL_ORBIS_RGBA8 };
    const struct { unsigned reg, bit; const char *field; } changes[] = {
        { 0xA292, 0, "PA_SC_MODE_CNTL_0.MSAA_ENABLE" }, { 0xA293, 16, "PA_SC_MODE_CNTL_1.PS_ITER_SAMPLE" },
        { 0xA2F8, 2, "PA_SC_AA_CONFIG.MSAA_NUM_SAMPLES" }, { 0xA2F8, 22, "PA_SC_AA_CONFIG.MSAA_EXPOSED_SAMPLES" },
        { 0xA201, 4, "DB_EQAA.PS_ITER_SAMPLES" }, { 0xA201, 1, "DB_EQAA.MAX_ANCHOR_SAMPLES" },
        { 0xA201, 8, "DB_EQAA.MASK_EXPORT_NUM_SAMPLES" }, { 0xA201, 14, "DB_EQAA.ALPHA_TO_MASK_NUM_SAMPLES" },
        { 0xA201, 25, "DB_EQAA.OVERRASTERIZATION_AMOUNT" }, { 0xA201, 27, "DB_EQAA.ENABLE_POSTZ_OVERRASTERIZATION" },
        { 0xA31D, 12, "CB_COLOR0_ATTRIB.NUM_SAMPLES" }, { 0xA31D, 16, "CB_COLOR0_ATTRIB.NUM_FRAGMENTS" },
        { 0xA200, 0, "DB_DEPTH_CONTROL.STENCIL_ENABLE" }, { 0xA200, 1, "DB_DEPTH_CONTROL.Z_ENABLE" },
        { 0xA200, 2, "DB_DEPTH_CONTROL.Z_WRITE_ENABLE" }, { 0xA200, 3, "DB_DEPTH_CONTROL.DEPTH_BOUNDS_ENABLE" },
        { 0xA203, 4, "DB_SHADER_CONTROL.Z_ORDER" }, { 0xA203, 6, "DB_SHADER_CONTROL.KILL_ENABLE" },
        { 0xA203, 12, "DB_SHADER_CONTROL.DEPTH_BEFORE_SHADER" }, { 0xA203, 8, "DB_SHADER_CONTROL.MASK_EXPORT_ENABLE" },
        { 0xA2DC, 0, "DB_ALPHA_TO_MASK.ALPHA_TO_MASK_ENABLE" }, { 0xC263, 0, "GE_VRS_RATE" },
        { 0xA019, 4, "DB_VRS_OVERRIDE_CNTL.VRS_OVERRIDE_RATE_X" }, { 0xA212, 6, "PA_CL_VRS_CNTL.HTILE_RATE_COMBINER_MODE" },
        { 0xA203, 0, "DB_SHADER_CONTROL.Z_EXPORT_ENABLE" }, { 0xA203, 1, "DB_SHADER_CONTROL.STENCIL_TEST_VAL_EXPORT_ENABLE" },
        { 0xA203, 2, "DB_SHADER_CONTROL.STENCIL_OP_VAL_EXPORT_ENABLE" }, { 0xA203, 7, "DB_SHADER_CONTROL.COVERAGE_TO_MASK_ENABLE" },
        { 0xA191, 1, "SPI_PS_INPUT_CNTL_0" }, { 0xA1B8, 0, "SPI_BARYC_CNTL" },
        { 0xA1C4, 0, "SPI_SHADER_Z_FORMAT" }, { 0xA000, 0, "DB_RENDER_CONTROL" },
    };
    for (unsigned i = 0; i < sizeof changes / sizeof *changes; i++) {
        unsigned reg = changes[i].reg, saved = rl_orbis_pm4_reg(p, reg);
        rl_orbis_pm4_space space = reg < 0xC000 ? RL_PM4_CONTEXT : RL_PM4_UCONFIG;
        p->written[space][reg - p->profile->ranges[space].first] = 0;
        reason = rl_orbis_graphics_select(&program, p, &pair);
        if (reg == 0xA203 || reg == 0xA019 || reg == 0xA212 || reg == 0xC263)
            CHECK(reason && strstr(reason, "unwritten") && strstr(reason, changes[i].field));
        else
            CHECK(!reason);
        set(p, reg, saved ^ (1u << changes[i].bit));
        for (unsigned guard = 0; guard < 2; guard++) {
            set(p, 0x2C0E, guard);
            p->error[0] = p->detail[0] = 0;
            CHECK(!rl_orbis_draw_catalog(&program, p, &packet, &draw));
            CHECK(strstr(p->error, changes[i].field) && !descriptor_reads);
        }
        set(p, reg, saved);
        CHECK(!rl_orbis_graphics_select(&program, p, &pair));
    }
    set(p, 0xA200, 2);
    set(p, 0xA010, 4);
    reason = rl_orbis_graphics_select(&program, p, &pair);
    CHECK(reason && strstr(reason, "DB_Z_INFO.NUM_SAMPLES"));
    set(p, 0xA200, 0);
    p->error[0] = p->detail[0] = 0;
    CHECK(!rl_orbis_draw_catalog(&program, p, &packet, &draw));
    CHECK(strstr(p->error, "indirect descriptor unreadable") && descriptor_reads == 1);
    rl_orbis_indirect discard_mips = recipe;
    discard_mips.sampler.buffer_byte_offset = 32;
    program.indirect = &discard_mips;
    p->read = read_discard_mips;
    set(p, 0x2C0E, 1);
    p->error[0] = p->detail[0] = 0;
    CHECK(!rl_orbis_draw_catalog(&program, p, &packet, &draw));
    if (!strstr(p->error, "perspective single-level view"))
        fprintf(stderr, "discard mip near miss: %s\n", p->error);
    CHECK(strstr(p->error, "perspective single-level view"));
    CHECK(strstr(rl_orbis_quad_stop(false, true, true), "VK_KHR_shader_quad_control"));
    CHECK(strstr(rl_orbis_quad_stop(true, false, true), "VK_KHR_shader_maximal_reconvergence"));
    CHECK(strstr(rl_orbis_quad_stop(true, true, false), "fragment subgroup QUAD"));
    CHECK(!rl_orbis_quad_stop(true, true, true));
    const char *const missing[] = { "Vulkan 1.2", "barycentric", "RTE", "signed zero", "vertexPipelineStoresAndAtomics",
                                    "fragmentStoresAndAtomics", "maximal_reconvergence", "quad_control", "subgroup QUAD" };
    for (unsigned i = 0; i < sizeof missing / sizeof *missing; i++) {
        reason = rl_orbis_joined_quad_stop(0x1FFu ^ (1u << i));
        CHECK(reason && strstr(reason, missing[i]));
    }
    CHECK(!rl_orbis_joined_quad_stop(0x1FF));
    const uint32_t base = 0x400000;
    const uint32_t page = RL_ORBIS_PAGE;
    CHECK_EQ(rl_orbis_init_space(NULL, false), 0);
    CHECK_EQ(rl_orbis_map_fixed(base, page, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    const uint32_t invalid_type[8] = { 1 };
    CHECK(rl_orbis_write(base + 20, invalid_type, sizeof invalid_type));
    catalog[0].requirements = RL_ORBIS_PS_INLINE_SAMPLER | RL_ORBIS_PS_TEXTURE | RL_ORBIS_PS_DX10_CLAMP |
                              RL_ORBIS_PS_COMBINED_SAMPLER | RL_ORBIS_PS_INDIRECT | RL_ORBIS_PS_PERSP_PARAM0 |
                              RL_ORBIS_PS_PARAM0_ZW | RL_ORBIS_PS_PARAM1;
    catalog[0].user_sgprs = 2;
    catalog[0].param_channels[0] = 0x3F;
    catalog[0].ps_input_addr = 2;
    catalog[0].color_format = 4;
    catalog[0].rsrc1_mode = 0xC0000;
    catalog[0].dx10_clamp_key = 1;
    catalog[1].requirements = RL_ORBIS_GS_VERTEX_PASSTHROUGH | RL_ORBIS_GS_PARAM0 | RL_ORBIS_GS_PARAM0_ZW | (1u << 8);
    set(p, 0x2C0A, 0xC0000);
    set(p, 0x2C0B, 4);
    set(p, 0xA1B3, 2);
    set(p, 0xA1B4, 2);
    set(p, 0xA1B8, 1u << 24);
    set(p, 0xA203, 0x10);
    set(p, 0xA192, 1);
    set(p, 0xA1B6, 2);
    set(p, 0xA1B1, 2);
    catalog[1].param_spv = module;
    catalog[1].param_spv_bytes = sizeof module;
    catalog[1].param_channels[0] = 0x1F;
    reason = rl_orbis_graphics_select(&program, p, &pair);
    CHECK(reason && strstr(reason, "PARAM1 shader reads unexported components") && !pair.rectangle_param1);
    catalog[1].param_channels[0] = 0x3F;
    const rl_orbis_indirect inline_image = { .version = 2, .image = { .scalar_byte_offset = 16, .words = 8 },
                                             .inline_sampler = { 1u << 27, 0, 0, 0 } };
    program.indirect = &inline_image;
    reason = rl_orbis_graphics_select(&program, p, &pair);
    if (reason)
        fprintf(stderr, "%s\n", reason);
    CHECK(!reason);
    const rl_orbis_pixel_load load = { .root = 1, .words = 4 };
    const rl_orbis_graphics saved_inline = catalog[0];
    set(p, 0x2C0A, 0x2C0000);
    set(p, 0x2C0B, 10);
    catalog[0].user_sgprs = 5;
    catalog[0].rsrc1_mode = 0x2C0000;
    catalog[0].dx10_clamp_key = 2;
    const rl_orbis_graphics indexed = catalog[0];
    rl_orbis_graphics shifted = indexed;
    shifted.requirements |= RL_ORBIS_PS_ARITHMETIC | (2u << 19);
    shifted.pixel_loads = &load;
    shifted.pixel_load_count = 1;
    shifted.param_channels[0] = 0x38;
    rl_orbis_indirect records[] = { { .version = 4 }, { .row = 2, .version = 7, .load_count = 1 } };
    program.indirect = records;
    CHECK(!rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair) && pair.pixel == catalog);
    program.graphics_count = 3;
    program.indirect_count = 2;
    for (unsigned legacy = 0; legacy <= 2; legacy += 2) {
        records[0].row = legacy;
        records[1].row = 2 - legacy;
        catalog[legacy] = indexed;
        catalog[2 - legacy] = shifted;
        for (unsigned bit = 0; bit <= 1; bit++) {
            set(p, 0xA1B8, bit << 24);
            reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
            if (reason)
                fprintf(stderr, "indexed/shifted collision: %s\n", reason);
            CHECK(!reason && pair.pixel == &catalog[bit ? legacy : 2 - legacy]);
        }
        set(p, 0xA1B8, 1);
        reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
        CHECK(reason && strstr(reason, "ambiguous AOT shader: pixel") && !pair.pixel);
        set(p, 0xA1B8, 1u << 24);
    }
    program.graphics_count = 2;
    program.indirect_count = 1;
    const rl_orbis_indirect snapshot_image = { .version = 7, .load_count = 1 };
    catalog[0] = shifted;
    set(p, 0xA010, 0);
    const rl_orbis_indirect mixed_image = { .version = 7, .load_count = 1, .samples = { { .dimension = 1 } } };
    program.indirect = &mixed_image;
    {
        catalog[0].packed_inputs = 0xCu;
        set(p, 0xA192, 0x3080001);
        reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
        if (reason)
            fprintf(stderr, "sampled packed PARAM1: %s\n", reason);
        CHECK(!reason && pair.use_param_spv);
        set(p, 0xA192, 0x1080001);
        CHECK(rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair));
        set(p, 0xA192, 0x3080001);
        catalog[0].packed_inputs |= 0x10;
        CHECK(rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair));
        set(p, 0xA192, 1);
        catalog[0] = shifted;
    }
    {
        rl_orbis_graphics vertex = catalog[1];
        catalog[1].requirements = RL_ORBIS_GS_VERTEX_PASSTHROUGH | RL_ORBIS_GS_POS0_ONLY;
        set(p, 0xA1B1, 0x80);
        catalog[0].requirements &= ~(RL_ORBIS_PS_PARAM1 | RL_ORBIS_PS_PARAM0_ZW | RL_ORBIS_PS_PERSP_PARAM0 |
                                     RL_ORBIS_PS_DECLARED_PARAMS);
        catalog[0].param_channels[0] = 0;
        set(p, 0xA1B6, 0);
        for (unsigned addr = 2; addr <= 0x302; addr += 0x300) {
            catalog[0].ps_input_addr = addr;
            set(p, 0xA1B3, addr);
            set(p, 0xA1B4, addr);
            reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
            if (reason)
                fprintf(stderr, "sampled zero parameters: %s\n", reason);
            CHECK(!reason && !pair.use_param_spv && pair.pixel_snapshot_images == &mixed_image);
            rl_orbis_indirect fetch = mixed_image;
            fetch.samples[0].inline_sampler[0] = UINT32_MAX;
            program.indirect = &fetch;
            reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
            CHECK(!reason && !pair.use_param_spv && pair.pixel_snapshot_images == &fetch);
            fetch.samples[0].query_lod = true;
            CHECK(rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair));
            fetch.samples[0].query_lod = false;
            fetch.samples[0].depth_compare = true;
            CHECK(rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair));
            fetch.samples[0].inline_sampler[0] = 0;
            fetch.samples[0].query_lod = true;
            CHECK(rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair));
            fetch.samples[0].depth_compare = false;
            fetch.samples[0].lod_clamp = true;
            CHECK(rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair));
            fetch.samples[0].query_lod = false;
            fetch.samples[0].inline_sampler[0] = UINT32_MAX;
            CHECK(rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair));
            fetch.samples[0].lod_clamp = false;
            fetch.samples[0].dimension = 5;
            CHECK(!rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair));
            CHECK(pair.pixel_snapshot_images == &fetch && !pair.use_param_spv);
            fetch.samples[0].dimension = 6;
            CHECK(rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair));
            program.indirect = &mixed_image;
            catalog[0].requirements |= RL_ORBIS_PS_QUAD_CONTROL;
            reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
            CHECK(!reason && pair.pixel == catalog && pair.pixel_snapshot_images == &mixed_image);
            set(p, 0xA1B3, addr ^ 2);
            CHECK(rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair));
            set(p, 0xA1B3, addr);
            catalog[0].requirements &= ~RL_ORBIS_PS_QUAD_CONTROL;
            set(p, 0xA1B6, 1);
            CHECK(rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair));
            set(p, 0xA1B6, 0);
            catalog[0].param_channels[0] = 1;
            CHECK(rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair));
            catalog[0].param_channels[0] = 0;
        }
        catalog[0] = shifted;
        catalog[1] = vertex;
        set(p, 0xA1B6, 2);
        set(p, 0xA1B1, 2);
        set(p, 0xA1B3, 2);
        set(p, 0xA1B4, 2);
    }
    catalog[0].flat_params = 2;
    set(p, 0xA192, 1025);
    reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
    if (reason)
        fprintf(stderr, "sampled mixed linkage: %s\n", reason);
    CHECK(!reason && pair.use_param_spv);
    {
        const unsigned layouts[] = { 1, 4, 0x20, 0x77, 0x402, 0x2002, 0x4002, 0x7F77 };
        for (unsigned reg = 0xA2FE; reg <= 0xA30A; reg += 4)
            set(p, reg, 0);
        set(p, 0xA30E, UINT32_MAX);
        set(p, 0xA30F, UINT32_MAX);
        for (unsigned i = 0; i < sizeof layouts / sizeof *layouts; ++i) {
            unsigned bc = (layouts[i] & 6) == 6 ? 0x4000 : 0;
            set(p, 0xA1B6, 2 | bc);
            catalog[0].ps_input_addr = layouts[i];
            set(p, 0xA1B4, layouts[i]);
            set(p, 0xA1B3, layouts[i]);
            reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
            if (reason)
                fprintf(stderr, "sampled launch %#x: %s\n", layouts[i], reason);
            CHECK(!reason && pair.use_param_spv);
            set(p, 0xA1B6, 2 | (bc ^ 0x4000));
            CHECK(rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair));
            set(p, 0xA1B6, 2 | bc);
            set(p, 0xA1B3, layouts[i] ^ 2);
            CHECK(rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair));
        }
        set(p, 0xA1B3, catalog[0].ps_input_addr);
        set(p, 0xA2FE, 1);
        reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
        CHECK(reason && strstr(reason, "sample locations"));
        set(p, 0xA2FE, 0);
        set(p, 0xA2F8, 1u << 28);
        reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
        CHECK(reason && strstr(reason, "sample coverage"));
        set(p, 0xA2F8, 0);
        set(p, 0xA30F, 0);
        CHECK(rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair));
        set(p, 0xA30E, 0);
        set(p, 0xA1B6, 2);
        set(p, 0xA1B3, 2);
        set(p, 0xA1B4, 2);
        catalog[0].ps_input_addr = 2;
    }
    set(p, 0xA192, 1);
    CHECK(rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair));
    catalog[0].flat_params = 4;
    CHECK(rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair));
    catalog[0] = shifted;
    {
        const rl_orbis_graphics vertex = catalog[1];
        catalog[0].requirements = (shifted.requirements & ~(RL_ORBIS_PS_DECLARED_PARAMS | RL_ORBIS_PS_PARAM0_ZW)) |
                                  (8u << 19) | (7u << 24);
        catalog[0].param_channels[0] = 0x11111111;
        catalog[1].requirements = (vertex.requirements & ~RL_ORBIS_GS_EXTRA_PARAMS) | (7u << 8);
        catalog[1].param_channels[0] = 0x11111111;
        set(p, 0xA1B6, 8);
        set(p, 0xA1B1, 14);
        for (unsigned i = 2; i < 8; i++)
            set(p, 0xA191 + i, i);
        reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
        CHECK(!reason && pair.use_param_spv);
        catalog[1].param_channels[0] &= 0x0FFFFFFF;
        reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
        CHECK(reason && strstr(reason, "PARAM7 shader reads unexported components"));
        catalog[1].param_channels[0] = 0x11111111;
        set(p, 0xA198, 6);
        CHECK(rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair));
        set(p, 0xA198, 7);
        for (unsigned i = 0; i < 3; i++) {
            const unsigned mismatch[] = { 7, 0x8008, 0x48 };
            set(p, 0xA1B6, mismatch[i]);
            CHECK(rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair));
        }
        catalog[0].requirements = (catalog[0].requirements & ~(RL_ORBIS_PS_DECLARED_PARAMS | RL_ORBIS_PS_LAST_EXTRA_PARAM)) |
                                  (12u << 19) | (11u << 24);
        catalog[0].param_channels[1] = 0x1111;
        catalog[1].requirements = (vertex.requirements & ~RL_ORBIS_GS_EXTRA_PARAMS) | (11u << 8);
        catalog[1].param_channels[1] = 0x1111;
        set(p, 0xA1B6, 12);
        set(p, 0xA1B1, 22);
        for (unsigned i = 8; i < 12; i++)
            set(p, 0xA191 + i, i);
        reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
        CHECK(!reason && pair.use_param_spv);
        catalog[0].param_channels[1] |= 0x10000;
        CHECK(rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair));
        catalog[0].param_channels[1] = 0x1111;
        catalog[1].param_channels[1] = 0x111;
        reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
        CHECK(reason && strstr(reason, "PARAM11 shader reads unexported components"));
        catalog[0].requirements = (catalog[0].requirements & ~(RL_ORBIS_PS_DECLARED_PARAMS | RL_ORBIS_PS_LAST_EXTRA_PARAM)) |
                                  (16u << 19) | (15u << 24);
        catalog[1].requirements = (vertex.requirements & ~RL_ORBIS_GS_EXTRA_PARAMS) | (15u << 8);
        catalog[0].param_channels[1] = catalog[1].param_channels[1] = 0x11111111;
        set(p, 0xA1B6, 16);
        set(p, 0xA1B1, 30);
        for (unsigned i = 12; i < 16; i++)
            set(p, 0xA191 + i, i);
        const unsigned boundaries[] = { 7, 8, 15 };
        for (unsigned k = 0; k < sizeof boundaries / sizeof *boundaries; ++k) {
            unsigned i = boundaries[k];
            catalog[0].packed_inputs = 3u << (2 * i);
            set(p, 0xA191 + i, 0x3080000 | i);
            reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
            CHECK(!reason && pair.use_param_spv);
            set(p, 0xA191 + i, 0x2080000 | i);
            CHECK(rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair));
            set(p, 0xA191 + i, i);
        }
        for (unsigned i = 12; i < 16; i++)
            set(p, 0xA191 + i, 0);
        catalog[1] = vertex;
        set(p, 0xA1B6, 2);
        set(p, 0xA1B1, 2);
        for (unsigned i = 2; i < 12; i++)
            set(p, 0xA191 + i, 0);
    }
    program.indirect = &snapshot_image;
    catalog[0] = shifted;
    {
        rl_orbis_graphics before_ngg = catalog[1];
        catalog[0].requirements |= (1u << 19) | (2u << 24);
        catalog[0].param_channels[0] |= 0x100;
        catalog[0].packed_inputs = 0x30;
        catalog[1].requirements = (catalog[1].requirements & ~(1u << 8)) | (2u << 8);
        catalog[1].param_channels[0] |= 0x100;
        set(p, 0xA1B8, 0);
        set(p, 0xA1B6, 3);
        set(p, 0xA1B1, 4);
        set(p, 0xA193, 0x3080002);
        reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
        if (reason)
            fprintf(stderr, "packed center linkage: %s\n", reason);
        CHECK(!reason && pair.use_param_spv);
        catalog[1].param_channels[0] &= ~0x100u;
        reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
        CHECK(reason && strstr(reason, "PARAM2 shader reads unexported components"));
        catalog[1].param_channels[0] |= 0x100;
        const uint32_t missing_half[] = { 2, 0x1080002, 0x2080002, 0x3080402, 0x3080020 };
        for (unsigned i = 0; i < sizeof missing_half / sizeof *missing_half; i++) {
            set(p, 0xA193, missing_half[i]);
            reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
            CHECK(reason && strstr(reason, "SPI_PS_INPUT_CNTL"));
        }
        set(p, 0xA193, 0x3080002);
        CHECK(rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLE_STRIP, &pair));
        catalog[0].requirements = RL_ORBIS_PS_PERSP_PARAM0 | RL_ORBIS_PS_PARAM1 | RL_ORBIS_PS_DISCARD |
                                  RL_ORBIS_PS_DX10_CLAMP | (4u << 19) | (3u << 24);
        catalog[0].ps_input_addr = 0x2b02;
        catalog[0].color_format = 9;
        catalog[0].param_channels[0] = 0x1111;
        catalog[0].flat_params = 8;
        catalog[1].requirements |= 1u << 8;
        catalog[1].param_channels[0] |= 0x1000;
        program.indirect_count = 0;
        set(p, 0xA203, 0x40);
        set(p, 0xA1C5, 9);
        set(p, 0xA1B3, 0x2b02);
        set(p, 0xA1B4, 0x2b02);
        set(p, 0xA1B6, 4);
        set(p, 0xA1B1, 6);
        set(p, 0xA194, 1027);
        reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
        if (reason)
            fprintf(stderr, "packed discard with flat P0: %s\n", reason);
        CHECK(!reason && pair.use_param_spv);
        set(p, 0xA194, 3);
        reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
        CHECK(reason && strstr(reason, "SPI_PS_INPUT_CNTL_3"));
        catalog[0].flat_params = 4;
        set(p, 0xA193, 0x3080402);
        reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
        CHECK(reason && strstr(reason, "FP16 interpolation"));
        set(p, 0xA194, 0);
        set(p, 0xA203, 0x10);
        set(p, 0xA1C5, 4);
        set(p, 0xA1B3, 2);
        set(p, 0xA1B4, 2);
        program.indirect_count = 1;
        catalog[1] = before_ngg;
        catalog[0] = shifted;
        set(p, 0xA1B8, 1u << 24);
        set(p, 0xA1B6, 2);
        set(p, 0xA1B1, 2);
        set(p, 0xA193, 0);
    }
    rl_orbis_indirect constant = { .version = 7, .load_count = 2,
        .samples = { { .constant_sampler = true, .dimension = 1 }, { .constant_sampler = true, .dimension = 1 } } };
    program.indirect = &constant;
    catalog[0] = shifted;
    catalog[0].requirements &= ~(RL_ORBIS_PS_PARAM1 | RL_ORBIS_PS_PARAM0_ZW | RL_ORBIS_PS_DECLARED_PARAMS);
    catalog[0].requirements |= 1u << 19;
    catalog[0].param_channels[0] = 3;
    set(p, 0xA1B6, 1);
    set(p, 0xA191, 1);
    reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_RECTANGLES, &pair);
    if (reason)
        fprintf(stderr, "rectangle ATTR0 from PARAM1: %s\n", reason);
    CHECK(!reason && pair.use_param_spv && !pair.rectangle_param1);
    for (unsigned i = 0; i < 2; i++) {
        catalog[1].param_channels[0] = 15u | (i << 4);
        reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_RECTANGLES, &pair);
        CHECK(reason && strstr(reason, "PARAM1 shader reads unexported components"));
    }
    catalog[1].param_channels[0] = 0x3F;
    catalog[1].param_spv = NULL;
    reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_RECTANGLES, &pair);
    CHECK(reason && strstr(reason, "missing NGG parameter module"));
    catalog[1].param_spv = module;
    set(p, 0xA191, 2);
    reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_RECTANGLES, &pair);
    CHECK(reason && strstr(reason, "SPI_PS_INPUT_CNTL_0.OFFSET"));
    set(p, 0xA191, 0);
    set(p, 0xA1B6, 2);
    program.indirect = &snapshot_image;
    const struct { unsigned format, mask; } center_exports[] = {
        { 1, 1 }, { 4, 3 }, { 9, 15 }, { 0x14, 0x13 }, { 0x44, 0x3F },
        { 0x411, 0xF11 }, { 0x444444, 0xF3FFFF }, { 0x44914941, 0xF3F1FF31 },
    };
    for (unsigned i = 0; i < sizeof center_exports / sizeof *center_exports; i++) {
        catalog[0] = shifted;
        catalog[0].color_format = center_exports[i].format;
        catalog[0].shader_mask = center_exports[i].mask;
        if (catalog[0].color_format > 15)
            catalog[0].requirements |= RL_ORBIS_PS_MRT;
        set(p, 0xA1C5, catalog[0].color_format);
        reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
        if (reason)
            fprintf(stderr, "center export %#x: %s\n", catalog[0].color_format, reason);
        CHECK(!reason && pair.pixel == catalog);
        catalog[0].wave_size = 32;
        CHECK(rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair));
        set(p, 0xA1B6, 0x8002);
        reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
        CHECK(reason && strstr(reason, "shifted sampler launch"));
        program.indirect = &mixed_image;
        reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
        CHECK(!reason && pair.pixel == catalog && pair.pixel->wave_size == 32);
        rl_orbis_graphics textured = catalog[0];
        catalog[0].requirements &= ~(RL_ORBIS_PS_INLINE_SAMPLER | RL_ORBIS_PS_TEXTURE |
                                     RL_ORBIS_PS_COMBINED_SAMPLER | RL_ORBIS_PS_INDIRECT);
        CHECK(rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair));
        program.indirect_count = 0;
        reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
        CHECK(!reason && pair.pixel == catalog && !pair.pixel_snapshot_images);
        catalog[0].pixel_loads = NULL;
        CHECK(rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair));
        catalog[0].pixel_loads = &load;
        catalog[0].param_channels[0] = 8;
        CHECK(rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair));
        program.indirect_count = 1;
        catalog[0] = textured;
        catalog[0].requirements |= RL_ORBIS_PS_QUAD_CONTROL;
        reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
        CHECK(!reason && pair.pixel == catalog && (pair.pixel->requirements & RL_ORBIS_PS_QUAD_CONTROL));
        catalog[0].requirements &= ~RL_ORBIS_PS_QUAD_CONTROL;
        program.indirect = &snapshot_image;
        catalog[0].wave_size = 64;
        CHECK(rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair));
        set(p, 0xA1B6, 2);
        catalog[0].shader_mask ^= 2;
        reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
        CHECK(reason && strstr(reason, "center sample export"));
        catalog[0].ps_input_addr = 0x302;
        set(p, 0xA1B3, 0x302);
        set(p, 0xA1B4, 0x302);
        program.indirect = &mixed_image;
        CHECK(rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair));
        catalog[0].shader_mask ^= 2;
        CHECK(!rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair));
        program.indirect = &snapshot_image;
        set(p, 0xA1B3, 2);
        set(p, 0xA1B4, 2);
    }
    catalog[0] = shifted;
    catalog[0].requirements |= RL_ORBIS_PS_MRT;
    const struct { unsigned bit; const char *field; } inputs[] = {
        { 0, "SPI_PS_INPUT_CNTL_0.OFFSET" },
        { 5, "SPI_PS_INPUT_CNTL_0.DEFAULT_VAL" },
        { 10, "SPI_PS_INPUT_CNTL_0.FLAT_SHADE" },
        { 11, "SPI_PS_INPUT_CNTL_0.ROTATE_PC_PTR" },
        { 13, "SPI_PS_INPUT_CNTL_0.CYL_WRAP" },
        { 17, "SPI_PS_INPUT_CNTL_0.PT_SPRITE_TEX" },
        { 18, "SPI_PS_INPUT_CNTL_0.DUP" },
        { 19, "SPI_PS_INPUT_CNTL_0.FP16_INTERP_MODE" },
        { 20, "SPI_PS_INPUT_CNTL_0.USE_DEFAULT_ATTR1" },
        { 21, "SPI_PS_INPUT_CNTL_0.DEFAULT_VAL_ATTR1" },
        { 23, "SPI_PS_INPUT_CNTL_0.PT_SPRITE_TEX_ATTR1" },
        { 24, "SPI_PS_INPUT_CNTL_0.ATTR0_VALID" },
        { 25, "SPI_PS_INPUT_CNTL_0.ATTR1_VALID" },
        { 31, "SPI_PS_INPUT_CNTL_0.reserved" },
    };
    const uint32_t formats[] = { 0x44444, 0x444444, 0x14 };
    for (unsigned i = 0; i < sizeof formats / sizeof *formats; i++) {
        catalog[0].color_format = formats[i];
        catalog[0].ps_input_addr = formats[i] == 0x14 ? 0x402 : 0x302;
        set(p, 0xA1B3, catalog[0].ps_input_addr);
        set(p, 0xA1B4, catalog[0].ps_input_addr);
        set(p, 0xA1C5, formats[i]);
        for (unsigned z = 0; z <= 0x10; z += 0x10) {
            set(p, 0xA203, z);
            reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
            if (reason)
                fprintf(stderr, "shifted MRT %#x order %#x: %s\n", formats[i], z, reason);
            CHECK(!reason && pair.pixel == catalog);
        }
        for (unsigned j = 0; j < sizeof inputs / sizeof *inputs; j++) {
            set(p, 0xA191, 1u << inputs[j].bit);
            reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
            if (!reason || !strstr(reason, inputs[j].field))
                fprintf(stderr, "input expected %s: %s\n", inputs[j].field, reason ? reason : "accepted");
            CHECK(reason && strstr(reason, inputs[j].field));
        }
        set(p, 0xA191, 0);
        rl_orbis_indirect z_sampler_record = snapshot_image;
        z_sampler_record.samples[0].constant_sampler = true;
        z_sampler_record.samples[0].dimension = 1;
        program.indirect = &z_sampler_record;
        reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
        if (formats[i] == 0x14) {
            if (reason)
                fprintf(stderr, "constant Z sampler: %s\n", reason);
            CHECK(!reason && pair.pixel == catalog);
            z_sampler_record.samples[0].dimension = 5;
            reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
        }
        CHECK(reason && strstr(reason, "PS constant snapshot sampler launch"));
        program.indirect = &snapshot_image;
        p->written[RL_PM4_CONTEXT][0x203] = 0;
        reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
        CHECK(reason && strstr(reason, "unwritten") && strstr(reason, "DB_SHADER_CONTROL.Z_ORDER"));
        for (unsigned j = 0; j < sizeof order / sizeof *order; j++) {
            set(p, 0xA203, order[j].value);
            reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
            CHECK(reason && strstr(reason, order[j].field));
        }
        set(p, 0xA203, 0x10);
        set(p, 0xA200, 2);
        reason = rl_orbis_graphics_select_draw(&program, p, RL_ORBIS_PRIM_TRIANGLES, &pair);
        CHECK(reason && strstr(reason, "DB_DEPTH_CONTROL.Z_ENABLE"));
        set(p, 0xA200, 0);
    }
    set(p, 0xA1B3, 2);
    set(p, 0xA1B4, 2);
    set(p, 0xA1C5, 4);
    catalog[0] = saved_inline;
    program.indirect = &inline_image;
    set(p, 0x2C0A, 0xC0000);
    set(p, 0x2C0B, 4);
    const struct { uint32_t root; const char *error; } image_cases[] = {
        { 0, "inline sampler image address or alignment" },
        { base + 2, "inline sampler image address or alignment" },
        { base + 16, "unsupported texture TYPE" },
        { base + 4, "unsupported texture TYPE" },
        { base + 8, "unsupported texture TYPE" },
        { base + page - 16, "inline sampler image requires one readable block" },
        { base + page - 32, "inline sampler image requires one readable block" },
    };
    for (unsigned i = 0; i < sizeof image_cases / sizeof *image_cases; i++) {
        set(p, 0x2C0C, image_cases[i].root);
        p->error[0] = p->detail[0] = 0;
        CHECK(!rl_orbis_draw_catalog(&program, p, &packet, &draw));
        if (!strstr(p->error, image_cases[i].error))
            fprintf(stderr, "inline image case %u: %s\n", i, p->error);
        CHECK(strstr(p->error, image_cases[i].error));
    }
    set(p, 0x2C0C, base + 16);
    const rl_orbis_vertex_tables unused_tables = { 0 };
    catalog[1].tables = &unused_tables;
    const uint32_t texture[] = { 0x5000, (3u << 30) | (56u << 20), (7u << 14) | 1u,
                                   0x91B00FAC, 0, 0x700000, 0, 0 };
    const struct { unsigned word, flip; const char *stop; } resource_cases[] = {
        { 2, 1u << 31, NULL },
        { 2, 0, NULL },
        { 2, 1u << 30, "unsupported texture WORD2 reserved" },
        { 5, 1u << 0, "unsupported texture ARRAY_PITCH" },
        { 5, 1u << 8, "unsupported texture MIN_LOD_WARN" },
        { 5, 1u << 23, "unsupported texture CORNER_SAMPLES" },
        { 5, 1u << 25, "unsupported texture LOD_HDW_CNT_EN" },
        { 5, 1u << 26, "unsupported texture PRT_DEFAULT" },
        { 5, 1u << 31, "unsupported texture BIG_PAGE" },
        { 5, 1u << 24, "unsupported texture WORD5 reserved" },
        { 3, 27u << 20, "unsupported texture RESOURCE_LEVEL" },
        { 3, 1u << 16, "unsupported texture BASE_LEVEL, LAST_LEVEL or MAX_MIP" },
    };
    for (unsigned i = 0; i < sizeof resource_cases / sizeof *resource_cases; i++) {
        uint32_t raw[8];
        memcpy(raw, texture, sizeof raw);
        raw[resource_cases[i].word] ^= resource_cases[i].flip;
        if (resource_cases[i].word == 5)
            raw[2] |= 1u << 31;
        CHECK(rl_orbis_write(base + 32, raw, sizeof raw));
        p->error[0] = p->detail[0] = 0;
        CHECK(!rl_orbis_draw_catalog(&program, p, &packet, &draw));
        const char *stop = resource_cases[i].stop;
        if (!stop)
            stop = "NGG table metadata without table fetch";
        bool matched = !strncmp(p->error, stop, strlen(stop));
        if (!matched)
            fprintf(stderr, "inline RESOURCE_LEVEL case %u: %s\n", i, p->error);
        CHECK(matched);
    }
    const struct { unsigned word, flip; const char *stop; } sampler_cases[] = {
        { 0, 1u << 9, "MAX_ANISO_RATIO" },
        { 0, 1u << 12, "DEPTH_COMPARE_FUNC" },
        { 0, 1u << 16, "ANISO_THRESHOLD" },
        { 0, 1u << 19, "MC_COORD_TRUNC" },
        { 0, 1u << 20, "FORCE_DEGAMMA" },
        { 0, 1u << 21, "ANISO_BIAS" },
        { 0, 1u << 27, "TRUNC_COORD" },
        { 0, 1u << 28, "DISABLE_CUBE_WRAP" },
        { 0, 1u << 29, "FILTER_MODE" },
        { 0, 1u << 31, "SKIP_DEGAMMA" },
        { 1, 1u << 0, "LOD MIN_LOD" },
        { 1, 1u << 24, "PERF_MIP" },
        { 1, 1u << 28, "PERF_Z" },
        { 2, 1u << 0, "LOD_BIAS" },
        { 2, 1u << 14, "LOD_BIAS_SEC" },
        { 2, 1u << 21, "XY_MAG_FILTER" },
        { 2, 1u << 23, "XY_MIN_FILTER" },
        { 2, 1u << 24, "Z_FILTER" },
        { 2, 1u << 28, "MIP_POINT_PRECLAMP" },
        { 2, 1u << 29, "ANISO_OVERRIDE" },
        { 2, 1u << 30, "BLEND_ZERO_PRT" },
        { 2, 1u << 31, "WORD2 reserved" },
        { 3, 1u << 0, "BORDER_COLOR_PTR" },
        { 3, 1u << 12, "WORD3 reserved" },
        { 2, 3u << 26, "MIP_FILTER" },
        { 3, 3u << 30, "BORDER_COLOR_TYPE" },
    };
    CHECK(rl_orbis_write(base + 32, texture, sizeof texture));
    for (unsigned i = 0; i < sizeof sampler_cases / sizeof *sampler_cases; i++) {
        rl_orbis_indirect changed = inline_image;
        changed.inline_sampler[sampler_cases[i].word] ^= sampler_cases[i].flip;
        program.indirect = &changed;
        p->error[0] = p->detail[0] = 0;
        CHECK(!rl_orbis_draw_catalog(&program, p, &packet, &draw));
        if (!strstr(p->error, sampler_cases[i].stop))
            fprintf(stderr, "inline sampler %s: %s\n", sampler_cases[i].stop, p->error);
        CHECK(strstr(p->error, sampler_cases[i].stop));
    }
    rl_orbis_pm4_free(p);
}
