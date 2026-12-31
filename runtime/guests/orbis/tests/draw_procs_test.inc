#include "draw_procs.h"

static unsigned proc_queries, proc_epoch;

static void RLVK_CALL proc_first(void) {}
static void RLVK_CALL proc_second(void) {}
static void RLVK_CALL proc_replacement(void) {}

static rlvk_proc RLVK_CALL proc_lookup(rlvk_handle device, const char *name)
{
    proc_queries++;
    if (device == 2)
        return proc_second;
    if (proc_epoch)
        return !strcmp(name, "vkCmdDraw") ? NULL : proc_replacement;
    return !strcmp(name, "vkCmdClearColorImage") || !strcmp(name, "vkCmdDrawIndexedIndirect") ? NULL : proc_first;
}

static rlvk_result RLVK_CALL proc_create(rlvk_handle phys, const rlvk_device_create_info *ci, const void *cb, rlvk_handle *out)
{
    (void)ci;
    (void)cb;
    *out = phys;
    return RLVK_SUCCESS;
}

TEST(pm4_draw_proc_lifetime)
{
    rlvk_dev a = { .phys = 1, .vkCreateDevice = proc_create, .vkGetDeviceProcAddr = proc_lookup };
    rlvk_dev b = a;
    b.phys = 2;
    rlvk_device_create_info ci = { 0 };
    proc_epoch = proc_queries = 0;
    CHECK_EQ(rl_vkdev_attempt(&a, ci), RLVK_SUCCESS);
    CHECK_EQ(rl_vkdev_attempt(&b, ci), RLVK_SUCCESS);
    rl_orbis_draw_load(&a);
    rl_orbis_draw_load(&b);
    CHECK_EQ(proc_queries, 2 * DRAW_PROC_COUNT);
    CHECK(DRAW_PROC(&a, CmdDraw) == proc_first);
    CHECK(!DRAW_PROC(&a, CmdClearColorImage));
    CHECK(!DRAW_PROC(&a, CmdDrawIndexedIndirect));
    CHECK(DRAW_PROC(&b, CmdDraw) == proc_second);
    CHECK_EQ(proc_queries, 2 * DRAW_PROC_COUNT);
    proc_epoch++;
    CHECK_EQ(rl_vkdev_attempt(&a, ci), RLVK_SUCCESS);
    CHECK(DRAW_PROC(&a, CreateSampler) == proc_replacement);
    rl_orbis_draw_load(&a);
    CHECK(!DRAW_PROC(&a, CmdDraw));
    CHECK(DRAW_PROC(&a, CmdClearColorImage) == proc_replacement);
    CHECK(DRAW_PROC(&b, CmdDraw) == proc_second);
    CHECK_EQ(proc_queries, 3 * DRAW_PROC_COUNT + 1);
}

static void *proc_reader(void *arg)
{
    const rlvk_dev *v = rl_vkdev();
    if (v && draw_procs_ready(v) && DRAW_PROC(v, CmdDraw))
        *(const rlvk_dev **)arg = v;
    return NULL;
}

TEST(pm4_draw_proc_accounting)
{
    CHECK(rl_orbis_compute_require());
    CHECK(rl_orbis_draw_require());
    const rlvk_dev *other = NULL;
    pthread_t reader;
    CHECK_EQ(pthread_create(&reader, NULL, proc_reader, &other), 0);
    int status = rl_vkdev_probe();
    CHECK_EQ(pthread_join(reader, NULL), 0);
    if (!T_NEED_VK(status))
        return;
    const rlvk_dev *v = rl_vkdev();
    CHECK(v && other == v && draw_procs_ready(v));
    rlvk_proc raw = v->vkGetDeviceProcAddr(v->device, "vkCreateImageView");
    CHECK(raw && DRAW_PROC(v, CreateImageView));
    CHECK((DRAW_PROC(v, CreateImageView) != raw) == rl_vkacct_on());
    CHECK(DRAW_PROC(v, CmdDraw) == v->vkGetDeviceProcAddr(v->device, "vkCmdDraw"));
    rlvk_dev copy = *v;
    CHECK(!draw_procs_ready(&copy));
    copy.vkGetDeviceProcAddr = proc_lookup;
    proc_epoch = 0;
    CHECK(!draw_procs_ready(&copy));
    CHECK(DRAW_PROC(&copy, CmdDraw) == proc_first);
}
