/**
 * @file test_nvn_stats.c
 * @brief The NVN use histogram (RELIFT_NVN_STATS): recorded commands, replay outcomes, proc lookups and calls, and
 * the file it writes.
 */
#include "nvn/nvn_priv.h"
#include "t.h"
#include "tc.h"

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define RET 0x7000000ull

/** @brief The text of path, NUL-terminated (static buffer). */
static const char *slurp(const char *path)
{
    static char buf[1 << 16];
    FILE *f = fopen(path, "r");
    if (!f)
        return "";
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    buf[n] = 0;
    fclose(f);
    return buf;
}

/** @brief A path in the test's temporary folder. */
static const char *temp_path(const char *name)
{
    static char p[512];
    const char *tmp = getenv("TMPDIR");
    snprintf(p, sizeof p, "%s/relift-nvn-stats-%d-%s", tmp && *tmp ? tmp : "/tmp", (int)getpid(), name);
    return p;
}

TEST(nvn_stats_counts_recorded_commands)
{
    nvn_stats_reset(NULL, true);
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000);
    uint64_t cb = heap + 0x400;
    c->x[0] = cb;
    c->x[1] = heap;
    c->x[2] = 0;
    c->x[3] = 0;
    c->x[30] = RET;
    CHECK_EQ(nvnh_nvnCommandBufferInitialize(c, t_mem()), RET);
    c->x[0] = cb;
    c->x[1] = heap;
    c->x[3] = 0x4000;
    c->x[30] = RET;
    CHECK_EQ(nvnh_nvnCommandBufferAddCommandMemory(c, t_mem()), RET);
    c->x[0] = cb;
    c->x[30] = RET;
    CHECK_EQ(nvnh_nvnCommandBufferBeginRecording(c, t_mem()), RET);
    for (unsigned i = 0; i < 3; i++) {
        c->x[0] = cb;
        c->x[1] = 3;
        c->x[2] = 0x80;
        c->x[30] = RET;
        CHECK_EQ(nvnh_nvnCommandBufferSetStencilRef(c, t_mem()), RET);
    }
    c->x[0] = cb;
    c->x[30] = RET;
    CHECK_EQ(nvnh_nvnCommandBufferEndRecording(c, t_mem()), RET);
    CHECK_EQ(nvn_stats_count(NVN_CMD_SET_STENCIL_REF, NVN_STATS_REC), 3);
    CHECK_EQ(nvn_stats_count(NVN_CMD_SET_STENCIL_MASK, NVN_STATS_REC), 0);
    nvn_stats_reset(NULL, false);
}

TEST(nvn_stats_splits_replays_by_outcome)
{
    nvn_stats_reset(NULL, true);
    nvn_stats_begin();
    nvn_stats_end(NVN_CMD_SET_STENCIL_REF, RL_OK, false);
    nvn_stats_begin();
    CHECK_EQ(nvn_stats_mark(NVN_STATS_IGNORED), RL_OK);
    nvn_stats_end(NVN_CMD_SAVE_ZCULL_DATA, RL_OK, false);
    nvn_stats_begin();
    nvn_stats_mark(NVN_STATS_PARTIAL);
    nvn_stats_mark(NVN_STATS_IGNORED);
    nvn_stats_end(NVN_CMD_SET_LINE_WIDTH, RL_OK, false);
    nvn_stats_begin();
    nvn_stats_end(NVN_CMD_SET_DEPTH_BOUNDS, -2, false);
    nvn_stats_begin();
    nvn_stats_end(NVN_CMD_CALL_COMMANDS, -2, true);
    nvn_stats_begin();
    nvn_stats_end(NVN_CMD_CLEAR_COLOR, RL_PENDING, false);
    CHECK_EQ(nvn_stats_count(NVN_CMD_SET_STENCIL_REF, NVN_STATS_OK), 1);
    CHECK_EQ(nvn_stats_count(NVN_CMD_SAVE_ZCULL_DATA, NVN_STATS_IGNORED), 1);
    CHECK_EQ(nvn_stats_count(NVN_CMD_SET_LINE_WIDTH, NVN_STATS_PARTIAL), 1);
    CHECK_EQ(nvn_stats_count(NVN_CMD_SET_LINE_WIDTH, NVN_STATS_IGNORED), 0);
    CHECK_EQ(nvn_stats_count(NVN_CMD_SET_DEPTH_BOUNDS, NVN_STATS_STOPPED), 1);
    CHECK_EQ(nvn_stats_count(NVN_CMD_CALL_COMMANDS, NVN_STATS_UNHANDLED), 1);
    CHECK_EQ(nvn_stats_count(NVN_CMD_CLEAR_COLOR, NVN_STATS_OK), 0);
    nvn_stats_reset(NULL, false);
}

TEST(nvn_stats_writes_procs_and_commands_with_gap_flags)
{
    const char *path = temp_path("w.tsv");
    nvn_stats_reset(path, true);
    nvn_stats_lookup("nvnQueueSubmitCommands", NVN_STATS_IMPL, 7);
    nvn_stats_call(7);
    nvn_stats_call(7);
    nvn_stats_lookup("nvnDeviceFoo", NVN_STATS_MISSING, 900);
    nvn_stats_lookup("nvnBlendStateSetDefaults", NVN_STATS_DRIVER, UINT32_MAX);
    nvn_stats_lookup("nvnBlendStateSetDefaults", NVN_STATS_DRIVER, UINT32_MAX);
    nvn_stats_cmd(NVN_CMD_SET_STENCIL_REF, NVN_STATS_REC);
    nvn_stats_cmd(NVN_CMD_SET_STENCIL_REF, NVN_STATS_OK);
    nvn_stats_cmd(NVN_CMD_SET_PATCH_SIZE, NVN_STATS_REC);
    nvn_stats_cmd(NVN_CMD_SET_PATCH_SIZE, NVN_STATS_OK);
    nvn_stats_cmd(NVN_CMD_SAVE_ZCULL_DATA, NVN_STATS_REC);
    nvn_stats_cmd(NVN_CMD_SAVE_ZCULL_DATA, NVN_STATS_IGNORED);
    CHECK(nvn_stats_write());
    const char *t = slurp(path);
    CHECK(strstr(t, "proc\tnvnQueueSubmitCommands\timpl\t1\t2\t\n") != NULL);
    CHECK(strstr(t, "proc\tnvnDeviceFoo\tmissing\t1\t0\tgap\n") != NULL);
    CHECK(strstr(t, "proc\tnvnBlendStateSetDefaults\tdriver\t2\t-\t\n") != NULL);
    CHECK(strstr(t, "cmd\tnvnCommandBufferSetStencilRef\t1\t1\t0\t0\t0\t0\t\n") != NULL);
    CHECK(strstr(t, "cmd\tnvnCommandBufferSetPatchSize\t1\t1\t0\t0\t0\t0\t\n") != NULL);
    CHECK(strstr(t, "cmd\tnvnCommandBufferSaveZCullData\t1\t0\t1\t0\t0\t0\tgap\n") != NULL);
    CHECK(strstr(t, "nvnCommandBufferSetStencilMask") == NULL);
    remove(path);
    nvn_stats_reset(NULL, false);
}

static uint64_t stats_builder_loader(rl_ctx *c, uint8_t *mem)
{
    static const char *const names[] = { "nvnProgramBuilderGetShaderCount", "nvnProgramBuilderGetSampleShading",
                                        "nvnProgramBuilderGetShaders", "nvnProgramBuilderGetSubroutineLinkageCount",
                                        "nvnProgramBuilderGetRayTracingModuleCount" };
    const char *name = (const char *)(mem + c->x[0]);
    c->x[0] = 0;
    for (unsigned i = 0; i < sizeof names / sizeof *names; i++)
        if (!strcmp(name, names[i]))
            c->x[0] = t_code(i + 1);
    return c->x[30];
}

static uint64_t stats_builder_getter(rl_ctx *c, uint8_t *mem)
{
    for (unsigned i = 0; i < 5; i++)
        if (c->pc == t_code(i + 1)) {
            c->x[0] = rl_ld64(mem, c->x[0] + 8 * i);
            break;
        }
    return c->x[30];
}

static void stats_builder_case(unsigned unsupported, const char *expected, const char *absent)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), builder = heap + 0x100, prog = heap + 0x200;
    uint8_t *mem = t_mem();
    c->sp = heap + 0x80000;
    uint64_t addrs[6];
    rl_fn fns[6] = { stats_builder_loader };
    for (unsigned i = 0; i < 6; i++) {
        addrs[i] = t_code(i);
        if (i)
            fns[i] = stats_builder_getter;
    }
    t_guest_fns(addrs, fns, 6);
    const rl_switch_hook *h = rl_nvn_switch_hook();
    uint64_t free_pc = 0x9000000;
    CHECK_EQ(h->start(h->user, &free_pc), 0);
    rl_dispatch_view(c);
    h->defined(h->user, "nvnBootstrapLoaderInternal", t_code(0));
    const char *path = temp_path("builder.tsv");
    nvn_stats_reset(path, true);
    uint64_t ret;
    CHECK_EQ(nvn_proc_call(c, mem, "nvnProgramInitializeFromBuilder", (uint64_t[]){ prog, builder }, 2, &ret), RL_OK);
    CHECK_EQ(ret, 1);
    CHECK(nvn_stats_write());
    bool plain = strstr(slurp(path), "note\tprogram.builder.programs\t1\n") && !strstr(slurp(path), expected);
    rl_st64(mem, builder + 8 * unsupported, 3);
    CHECK_EQ(nvn_proc_call(c, mem, "nvnProgramInitializeFromBuilder", (uint64_t[]){ prog + 8, builder }, 2, NULL), RL_PENDING);
    CHECK(nvn_stats_write());
    const char *lines = slurp(path);
    CHECK(strstr(lines, expected));
    CHECK(plain);
    CHECK(strstr(lines, "note\tprogram.builder.programs\t2\n"));
    CHECK(!strstr(lines, absent));
    nvn_stats_reset(NULL, false);
    remove(path);
}

TEST(nvn_stats_builder_counts_rejected_linkage)
{
    stats_builder_case(3, "note\tprogram.builder.linkage\t1\n", "note\tprogram.builder.modules\t");
}

TEST(nvn_stats_builder_counts_rejected_modules)
{
    stats_builder_case(4, "note\tprogram.builder.modules\t1\n", "note\tprogram.builder.linkage\t");
}

TEST(nvn_stats_counts_only_non_null_extended_stage_data)
{
    rl_ctx *c = t_boot(NULL);
    uint64_t heap = t_heap(c, 0x200000), prog = heap + 0x100, ext = heap + 0x200, code = heap + 0x1000;
    uint8_t *mem = t_mem();
    static const uint8_t stop[12] = { 0x47, 0x79, 0, 0, 0xf0, 0xff, 0xff, 0xff, 0xff, 0xff, 0x83, 0x03 };
    rl_st32(mem, code, 1u | 4u << 5 | 1u << 10);
    memcpy(mem + code + 0x80, stop, sizeof stop);
    rl_st64(mem, ext, code);
    const char *path = temp_path("extended.tsv");
    nvn_stats_reset(path, true);
    c->x[0] = prog;
    c->x[30] = RET;
    CHECK_EQ(nvnh_nvnProgramInitialize(c, mem), RET);
    CHECK_EQ(c->x[0], 1);
    for (unsigned i = 0; i < 2; i++) {
        c->x[0] = prog;
        c->x[1] = 1;
        c->x[2] = ext;
        c->x[30] = RET;
        if (i)
            rl_st64(mem, ext + 16, heap + 0x300);
        CHECK_EQ(nvnh_nvnProgramSetShadersExt(c, mem), i ? RL_PENDING : RET);
    }
    CHECK(nvn_stats_write());
    CHECK(strstr(slurp(path), "note\tprogram.set_shaders_ext.stages\t2\n"));
    CHECK(strstr(slurp(path), "note\tprogram.set_shaders_ext.extras\t1\n"));
    nvn_stats_reset(NULL, false);
    remove(path);
}

TEST(nvn_stats_off_counts_nothing)
{
    nvn_stats_reset(NULL, false);
    nvn_stats_cmd(NVN_CMD_SET_STENCIL_REF, NVN_STATS_REC);
    nvn_stats_begin();
    nvn_stats_end(NVN_CMD_SET_STENCIL_REF, RL_OK, false);
    CHECK_EQ(nvn_stats_count(NVN_CMD_SET_STENCIL_REF, NVN_STATS_REC), 0);
    CHECK_EQ(nvn_stats_count(NVN_CMD_SET_STENCIL_REF, NVN_STATS_OK), 0);
    CHECK(!nvn_stats_write());
}
