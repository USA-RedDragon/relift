#include "ps_desc.h"
#include "runner.h"

#include <string.h>

TEST(ps_desc_prefix)
{
    uint32_t prefix[6];
    rl_ps_desc_write(prefix, RL_PS_DESC_INVALID, UINT64_C(0x30000000b), 2, 42, 7);
    const uint32_t invalid[] = { 2, 11, 3, 2, 42, 7 };
    CHECK(!memcmp(prefix, invalid, sizeof prefix));
    rl_ps_desc_write(prefix, RL_PS_DESC_UNKNOWN, 1, 2, 3, 4);
    const uint32_t zero[6] = { 0 };
    CHECK(!memcmp(prefix, zero, sizeof prefix));
}
typedef struct fixture {
    rl_ps_refill bytes;
    rl_ps_desc_use uses[RL_PS_DESC_LIMIT];
    rl_ps_request requests[2];
    rl_ps_desc_pin pins[2];
    rl_ps_desc_plan plan;
    rl_ps_desc_table table;
} fixture;

static void setup(fixture *f)
{
    memset(f, 0, sizeof *f);
    f->bytes.epoch = UINT64_C(0x30000000b);
    f->bytes.site_count = 3;
    f->bytes.count = 2;
    f->bytes.sites[2].words = 16;
    f->bytes.sites[0].words = 8;
    f->bytes.entries[0].site = 2;
    f->bytes.entries[1].site = 0;
    f->bytes.entries[0].span.bytes = 64;
    f->bytes.entries[1].span.bytes = 32;
    f->bytes.entries[1].data[4] = (1u << 27) | 18;
    for (unsigned i = 0; i < RL_PS_DESC_LIMIT; ++i)
        f->uses[i] = (rl_ps_desc_use){ .node = 42 + i, .binding = 3 + i + (i >= 4),
                                      .op = RL_PS_SAMPLE_2D, .image = { 2, 0 }, .sampler = { 0, 4 } };
    for (unsigned i = 0; i < 2; ++i) {
        f->requests[i] = (rl_ps_request){ .claimed = 1, .kind = 2, .epoch_lo = 11, .epoch_hi = 3,
                                         .attempt = 2 + i, .site = 42 + i };
        f->pins[i] = (rl_ps_desc_pin){ .epoch = f->bytes.epoch, .attempt = 4, .version = 7,
                                      .op = RL_PS_SAMPLE_2D, .pair = { 100 + i, 200 + i },
                                      .words = { 50 + i, 56u << 20, 0x80000000u, 0x90000facu,
                                                 0, 0, 0, 0, (1u << 27) | 18, 0, 0, 0 } };
        memcpy(f->bytes.entries[0].data + 8 * i, f->pins[i].words, 8 * sizeof(uint32_t));
    }
    f->plan = (rl_ps_desc_plan){ .bytes = &f->bytes, .attempt = 4, .repeats = 4, .version = 7,
                                 .uses = f->uses, .use_count = 2, .capacity = RL_PS_DESC_LIMIT,
                                 .requests = f->requests, .request_count = 2,
                                 .pins = f->pins, .pin_count = 1, .inert = { 1, 2 } };
}

static void stopped(fixture *f, const char *reason)
{
    const char *stop = rl_ps_desc_build(&f->plan, &f->table);
    CHECK(stop && !strcmp(stop, reason));
    CHECK_EQ(f->table.count, 0);
    CHECK_EQ(f->table.rows[0].record[0], 0);
    CHECK_EQ(f->table.rows[0].pair.view, 0);
}

TEST(ps_desc_shared)
{
    fixture f;
    setup(&f);
    CHECK(!rl_ps_desc_build(&f.plan, &f.table));
    CHECK_EQ(f.table.count, 2);
    for (unsigned i = 0; i < 2; ++i) {
        const rl_ps_desc_row *row = &f.table.rows[i];
        const uint32_t prefix[] = { 1, 11, 3, 4, 42 + i, 7 };
        CHECK_EQ(row->binding, 3 + i);
        CHECK_EQ(row->pair.view, 100);
        CHECK_EQ(row->pair.sampler, 200);
        CHECK(!memcmp(row->record, prefix, sizeof prefix));
        CHECK(!memcmp(row->record + 6, f.pins[0].words, sizeof f.pins[0].words));
    }
    f.plan.request_count = 1;
    CHECK(!rl_ps_desc_build(&f.plan, &f.table));
    const uint32_t zero[18] = { 0 };
    CHECK(!memcmp(f.table.rows[1].record, zero, sizeof zero));
    CHECK_EQ(f.table.rows[1].pair.view, 1);
    CHECK_EQ(f.table.rows[1].pair.sampler, 2);
}

TEST(ps_desc_changed)
{
    fixture f;
    setup(&f);
    f.uses[1].image.first = 8;
    f.plan.pin_count = 2;
    CHECK(!rl_ps_desc_build(&f.plan, &f.table));
    CHECK_EQ(f.table.rows[1].pair.view, 101);
    CHECK_EQ(f.table.rows[1].pair.sampler, 201);
    CHECK_EQ(f.table.rows[1].record[6], 51);
    f.plan.attempt = f.plan.repeats = 5;
    f.bytes.entries[0].data[8] = 52;
    f.pins[0].attempt = f.pins[1].attempt = 5;
    f.pins[1].words[0] = 52;
    f.pins[1].pair.view = 102;
    CHECK(!rl_ps_desc_build(&f.plan, &f.table));
    CHECK_EQ(f.table.rows[1].record[6], 52);
    CHECK_EQ(f.table.rows[0].record[3], 5);
    CHECK_EQ(f.table.rows[1].pair.view, 102);
    f.pins[1].attempt--;
    stopped(&f, "PS descriptor pin");
    f.pins[1].attempt++;
    f.pins[1].words[0]--;
    stopped(&f, "PS descriptor pin");
    f.pins[1].words[0]++;
    f.pins[1].version++;
    stopped(&f, "PS descriptor pin");
}

TEST(ps_desc_request)
{
    fixture f;
    setup(&f);
    f.requests[1].site = 1;
    stopped(&f, "PS descriptor node");
    f.requests[1].site = 42;
    stopped(&f, "PS descriptor duplicate");
    f.requests[1].site = 43;
    f.requests[1].attempt = 4;
    stopped(&f, "PS descriptor attempt");
    f.requests[1].attempt = 3;
    f.requests[1].words = 1;
    stopped(&f, "PS descriptor request");
    f.requests[1].words = 0;
    f.requests[1].epoch_lo++;
    stopped(&f, "PS descriptor epoch");
    f.requests[1].epoch_lo--;
    f.uses[1].sampler.first = UINT32_MAX;
    stopped(&f, "PS descriptor bytes");
    f.uses[1].sampler.first = 4;
    f.bytes.entries[1].span.bytes = 31;
    stopped(&f, "PS descriptor bytes");
    f.bytes.entries[1].span.bytes = 32;
    f.bytes.count = 1;
    stopped(&f, "PS descriptor bytes");
}

TEST(ps_desc_invalid)
{
    fixture f;
    setup(&f);
    f.bytes.entries[0].data[1] = 511u << 20;
    f.pins[0].words[1] = 511u << 20;
    CHECK(!rl_ps_desc_build(&f.plan, &f.table));
    const rl_ps_desc_row *row = &f.table.rows[0];
    CHECK_EQ(row->record[0], 2);
    CHECK_EQ(row->record[7], 511u << 20);
    CHECK(!strcmp(row->invalid, "PS descriptor format"));
    CHECK_EQ(row->pair.view, 1);
    CHECK_EQ(row->pair.sampler, 2);
    f.bytes.entries[0].data[1] = 56u << 20;
    f.bytes.entries[1].data[5] = 1;
    CHECK(!rl_ps_desc_build(&f.plan, &f.table));
    CHECK_EQ(row->record[0], 2);
    CHECK(!strcmp(row->invalid, "PS descriptor sampler"));
    f.bytes.entries[0].data[6] = 1;
    CHECK(!rl_ps_desc_build(&f.plan, &f.table));
    CHECK_EQ(row->record[0], 2);
    CHECK(!strcmp(row->invalid, "PS descriptor layout"));
    f.bytes.entries[0].data[6] = 0;
    f.plan.use_count = f.plan.request_count = 1;
    f.uses[0].op = f.pins[0].op = RL_PS_LOAD_2D;
    f.pins[0].words[1] = 56u << 20;
    f.pins[0].words[8] = 0;
    CHECK(!rl_ps_desc_build(&f.plan, &f.table));
    CHECK_EQ(row->record[0], 1);
    for (unsigned i = 14; i < 18; ++i)
        CHECK_EQ(row->record[i], 0);
}

TEST(ps_desc_limits)
{
    fixture f;
    setup(&f);
    f.plan.use_count = RL_PS_DESC_LIMIT;
    CHECK(!rl_ps_desc_build(&f.plan, &f.table));
    CHECK_EQ(f.table.rows[4].binding, 8);
    CHECK_EQ(f.table.rows[127].binding, 131);
    ++f.plan.use_count;
    stopped(&f, "PS descriptor limit");
    f.plan.use_count = 2;
    f.plan.capacity = 1;
    stopped(&f, "PS descriptor limit");
    f.plan.capacity = 2;
    f.plan.repeats = RL_PS_REPEATS + 1;
    stopped(&f, "PS descriptor limit");
    f.plan.repeats = 4;
    f.uses[1].binding = 7;
    stopped(&f, "PS descriptor metadata");
    f.uses[1].binding = 4;
    f.pins[0].pair.view = f.plan.inert.view;
    stopped(&f, "PS descriptor pin");
    f.plan.inert.sampler = 0;
    stopped(&f, "PS descriptor inert");
}
