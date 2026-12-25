/**
 * @file test_mig_task.c
 * @brief The task MIG routines (3400 to 3465) sent to the task port with mach_msg2, against what the Mac answers an
 * ordinary process (oracle task1.c on Mac14,3, macOS 26.4.1): task_info's flavors and counts, task_threads, the
 * registered and special ports, exception ports grouped as the kernel groups them, the policies, the dyld
 * registration routines, the identity token, semaphore_destroy, and the routines the Mac refuses.
 */
#include "mhost.h"
#include "mig_test.h"

static uint64_t g_mem;

uint64_t mt_scratch(void)
{
    static const rl_guest_desc guest = { .name = "macos", .page_size = MAC_PAGE, .address_bits = 47, .tick_hz = 24000000 };
    if (!mac.vm.base && (rl_core_init(&guest, rl_arm64_cpu()) != 0 || rl_vm_init(&mac.vm, MAC_RESERVE_BITS, 0) != 0))
        return 0;
    if (!g_mem && rl_vm_set(&mac.vm, 0x250000000ull, 4 * MAC_PAGE, RL_VM_RW, 1, RL_VM_FRESH) == 0)
        g_mem = 0x250000000ull;
    if (!mac.heap_next)
        mac.heap_next = MAC_HEAP_LO;
    return g_mem;
}

static uint64_t call(msg *m, int32_t id) { return mt_send(NULL, m, id, sizeof m->w); }

/** @brief Sends m and returns the simple reply's return code. */
static int32_t rc(msg *m, int32_t id)
{
    EXPECT(call(m, id), 0u);
    return mt_simple(m, id, 0x1200u);
}

static void fresh(void)
{
    mac_ipc_reset();
    CHECK(mt_scratch() != 0);
}

TEST(task_info_answers_each_flavor_with_the_macs_counts)
{
    fresh();
    static const struct {
        int32_t flavor;
        int32_t ret;
        uint32_t count;
    } want[] = {
        { 0, 4, 0 },   { 1, 0, 8 },   { 2, 0, 8 },   { 3, 0, 4 },   { 4, 0, 8 },   { 5, 0, 8 },   { 6, 0, 8 },
        { 7, 0, 8 },   { 8, 4, 0 },   { 9, 4, 0 },   { 10, 0, 1 },  { 11, 28, 0 }, { 12, 28, 0 }, { 13, 0, 2 },
        { 14, 4, 0 },  { 15, 0, 8 },  { 16, 0, 4 },  { 17, 0, 5 },  { 18, 0, 10 }, { 19, 0, 16 }, { 20, 0, 12 },
        { 21, 0, 94 }, { 22, 0, 93 }, { 23, 0, 93 }, { 24, 4, 0 },  { 25, 0, 8 },  { 26, 0, 94 }, { 27, 46, 0 },
        { 28, 0, 1 },  { 29, 46, 0 }, { 30, 46, 0 }, { 31, 46, 0 }, { 32, 0, 1 },  { 33, 0, 1 },  { 34, 4, 0 },
        { 40, 4, 0 },  { -1, 4, 0 },
    };
    msg m;
    for (unsigned i = 0; i < sizeof want / sizeof *want; i++) {
        REQ(&m, MAC_NAME_TASK, (uint32_t)want[i].flavor, 94);
        CHECK_EQ(rc(&m, 3405), want[i].ret);
        if (!want[i].ret) {
            CHECK_EQ(W(&m, 36), want[i].count);
            CHECK_EQ(W(&m, 4), 40 + 4 * want[i].count);
        }
    }
    REQ(&m, MAC_NAME_TASK, 10, 94);
    rc(&m, 3405);
    CHECK_EQ(W(&m, 40), 31u);
    REQ(&m, MAC_NAME_TASK, 28, 94);
    rc(&m, 3405);
    CHECK_EQ(W(&m, 40), 3u);
    REQ(&m, MAC_NAME_TASK, 33, 94);
    rc(&m, 3405);
    CHECK_EQ(W(&m, 40), 0x103u);
}

TEST(task_info_counts_below_the_flavors_are_refused_and_vm_info_picks_its_revision)
{
    fresh();
    static const uint32_t cases[][3] = {
        { 3, 3, 0 },   { 3, 4, 4 },   { 4, 7, 0 },   { 4, 8, 8 },   { 5, 9, 8 },   { 18, 9, 0 },  { 18, 10, 10 },
        { 20, 11, 0 }, { 20, 12, 12 }, { 2, 7, 0 },  { 1, 8, 8 },   { 1, 9, 8 },   { 17, 3, 0 },  { 17, 4, 4 },
        { 17, 6, 5 },  { 22, 35, 0 }, { 22, 36, 36 }, { 22, 37, 36 }, { 22, 38, 38 }, { 22, 41, 38 }, { 22, 42, 42 },
        { 22, 54, 42 }, { 22, 84, 84 }, { 22, 86, 86 }, { 22, 87, 87 }, { 22, 89, 89 }, { 22, 92, 89 }, { 22, 93, 93 },
        { 21, 11, 0 }, { 21, 12, 12 }, { 21, 17, 17 }, { 26, 21, 0 }, { 26, 22, 22 }, { 26, 24, 24 }, { 28, 0, 0 },
        { 28, 2, 1 },  { 15, 7, 0 },  { 15, 9, 8 },  { 13, 1, 0 },  { 13, 3, 2 },  { 19, 15, 0 }, { 10, 0, 0 },
        { 25, 7, 0 },  { 7, 7, 0 },   { 16, 3, 0 },  { 32, 0, 0 },  { 33, 2, 1 },
    };
    msg m;
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++) {
        REQ(&m, MAC_NAME_TASK, cases[i][0], cases[i][1]);
        int32_t kr = rc(&m, 3405);
        CHECK_EQ(kr, cases[i][2] ? 0 : 4);
        if (!kr)
            CHECK_EQ(W(&m, 36), cases[i][2]);
    }
    REQ(&m, MAC_NAME_TASK, 3);
    CHECK_EQ(rc(&m, 3405), MT_MIG_BAD_ARGUMENTS);
    REQ(&m, MAC_NAME_TASK, 3, 4);
    m.complex = true;
    m.w[6] = 0;
    CHECK_EQ(rc(&m, 3405), MT_MIG_BAD_ARGUMENTS);
}

TEST(task_dyld_info_points_at_dyld_s_registered_image_infos)
{
    fresh();
    uint64_t a[8] = { 0xf, 0, 0, 0, 0x1234000, 0, 0, 0 }, r[2];
    CHECK_EQ(mac_proc_info(a, r), 0);
    msg m;
    REQ(&m, MAC_NAME_TASK, 17, 5);
    CHECK_EQ(rc(&m, 3405), 0);
    CHECK_EQ(W(&m, 36), 5u);
    CHECK_EQ(W64(&m, 40), 0x1234000u);
    CHECK_EQ(W64(&m, 48), 0x170u);
    CHECK_EQ(W(&m, 56), 1u);
    a[4] = 0;
    CHECK_EQ(mac_proc_info(a, r), 0);
}

TEST(task_threads_hands_out_the_thread_ports_out_of_line)
{
    fresh();
    msg m;
    EMPTY(&m, MAC_NAME_TASK);
    uint32_t before = mt_urefs(MAC_NAME_THREAD);
    CHECK_EQ(call(&m, 3402), 0u);
    mt_complex(&m, 3402, 56, 1);
    CHECK_EQ(W(&m, 36), 0x02110101u);
    CHECK_EQ(W(&m, 40), 1u);
    CHECK_EQ(W(&m, 48), 1u);
    CHECK_EQ(W(&m, 52), 1u);
    uint32_t name = 0;
    CHECK(mac_copyin(&name, W64(&m, 28), 4));
    CHECK_EQ(name, MAC_NAME_THREAD);
    CHECK_EQ(mt_urefs(MAC_NAME_THREAD), before + 1);
    EMPTY(&m, MAC_NAME_TASK);
    CHECK_EQ(mt_send(NULL, &m, 3402, 40), (uint64_t)MT_RCV_TOO_LARGE);
    CHECK_EQ(mt_urefs(MAC_NAME_THREAD), before + 1);
}

TEST(mach_ports_register_and_lookup_keep_three_rights)
{
    fresh();
    uint32_t r1 = mt_port(), r2 = 0;
    mac_ipc_allocate(MAC_RIGHT_RECEIVE, &r2);
    msg m;
    EMPTY(&m, MAC_NAME_TASK);
    CHECK_EQ(call(&m, 3404), 0u);
    mt_complex(&m, 3404, 64, 3);
    CHECK_EQ(W(&m, 28), MAC_NAME_BOOTSTRAP);
    CHECK_EQ(W(&m, 36), 0x110000u);
    CHECK_EQ(W(&m, 40), 0u);
    CHECK_EQ(W(&m, 52), 0u);
    memset(&m, 0, sizeof m);
    m.dest = MAC_NAME_TASK;
    m.complex = true;
    uint32_t d[10] = { 3, r1, 0, 0x130000, r2, 0, 0x140000, 0, 0, 0x130000 };
    memcpy(&m.w[6], d, sizeof d);
    m.len = 64;
    CHECK_EQ(rc(&m, 3403), 0);
    EMPTY(&m, MAC_NAME_TASK);
    CHECK_EQ(call(&m, 3404), 0u);
    CHECK_EQ(W(&m, 28), r1);
    CHECK_EQ(W(&m, 40), r2);
    CHECK_EQ(W(&m, 52), 0u);
    CHECK_EQ(mt_urefs(r1), 2u);
    CHECK_EQ(mt_type(r2), (uint32_t)(MAC_TYPE_SEND | MAC_TYPE_RECEIVE));
}

TEST(special_ports_read_and_set_as_an_ordinary_process_may)
{
    fresh();
    msg m;
    static const int32_t get[13] = { 4, 53, 0, 0, 0, 0, 0, 4, 4, 0, 0, 4, 4 };
    uint32_t names[13] = { 0 };
    for (int w = 0; w < 13; w++) {
        REQ(&m, MAC_NAME_TASK, (uint32_t)w);
        CHECK_EQ(call(&m, 3409), 0u);
        if (get[w]) {
            CHECK_EQ(mt_simple(&m, 3409, 0x1200u), get[w]);
            continue;
        }
        mt_complex(&m, 3409, 40, 1);
        CHECK_EQ(W(&m, 36), 0x110000u);
        names[w] = W(&m, 28);
        CHECK(names[w] != 0);
    }
    CHECK_EQ(names[2], MAC_NAME_HOST);
    CHECK_EQ(names[4], MAC_NAME_BOOTSTRAP);
    CHECK(names[3] != MAC_NAME_TASK && names[5] != names[6] && names[9] != names[10]);
    uint32_t r1 = mt_port();
    static const int32_t set[13] = { 4, 8, 8, 4, 0, 4, 4, 4, 4, 8, 0, 4, 4 };
    for (int w = 0; w < 13; w++) {
        uint32_t v = (uint32_t)w;
        PORT_REQ(&m, MAC_NAME_TASK, r1, MAC_MSGT_COPY_SEND, &v, 1);
        CHECK_EQ(rc(&m, 3410), set[w]);
    }
    REQ(&m, MAC_NAME_TASK, 4);
    CHECK_EQ(call(&m, 3409), 0u);
    CHECK_EQ(W(&m, 28), r1);
    REQ(&m, MAC_NAME_TASK, 10);
    CHECK_EQ(call(&m, 3409), 0u);
    CHECK_EQ(W(&m, 28), r1);
    REQ(&m, MAC_NAME_TASK, 2);
    CHECK_EQ(call(&m, 3409), 0u);
    CHECK_EQ(W(&m, 28), MAC_NAME_HOST);
    uint32_t four = 4;
    PORT_REQ(&m, MAC_NAME_TASK, 0, MAC_MSGT_COPY_SEND, &four, 1);
    CHECK_EQ(rc(&m, 3410), 0);
    REQ(&m, MAC_NAME_TASK, 4);
    CHECK_EQ(call(&m, 3409), 0u);
    mt_complex(&m, 3409, 40, 1);
    CHECK_EQ(W(&m, 28), 0u);
    REQ(&m, MAC_NAME_TASK, 4);
    CHECK_EQ(rc(&m, 3410), MT_MIG_BAD_ARGUMENTS);
}

/** @brief The groups of a get-exception-ports reply: count, then masks, ports, behaviors, flavors. */
static uint32_t exc_groups(const msg *m, uint32_t *masks, uint32_t *ports, uint32_t *beh, uint32_t *fl)
{
    uint32_t n = W(m, 420);
    for (uint32_t j = 0; j < n; j++) {
        masks[j] = W(m, 424 + 4 * j);
        beh[j] = W(m, 424 + 4 * n + 4 * j);
        fl[j] = W(m, 424 + 8 * n + 4 * j);
        ports[j] = W(m, 28 + 12 * j);
    }
    return n;
}

static void set_exc(msg *m, uint32_t port, uint32_t disp, uint32_t mask, uint32_t behavior, uint32_t flavor)
{
    uint32_t v[3] = { mask, behavior, flavor };
    PORT_REQ(m, MAC_NAME_TASK, port, disp, v, 3);
}

TEST(exception_ports_are_kept_per_type_and_grouped_like_the_kernel)
{
    fresh();
    msg m;
    uint32_t masks[16], ports[16], beh[16], fl[16];
    REQ(&m, MAC_NAME_TASK, 0x3ffe);
    CHECK_EQ(call(&m, 3414), 0u);
    mt_complex(&m, 3414, 448, 32);
    CHECK_EQ(exc_groups(&m, masks, ports, beh, fl), 2u);
    CHECK_EQ(masks[0], 0x17feu);
    CHECK_EQ(ports[0], 0u);
    CHECK_EQ(masks[1], 0x2800u);
    uint32_t crash = ports[1];
    CHECK(crash != 0);
    CHECK_EQ(beh[1], 0xa0000004u);
    CHECK_EQ(fl[1], 1u);
    REQ(&m, MAC_NAME_TASK, 0);
    CHECK_EQ(call(&m, 3414), 0u);
    mt_complex(&m, 3414, 424, 32);
    REQ(&m, MAC_NAME_TASK, 0x80000000u);
    CHECK_EQ(rc(&m, 3414), 4);
    uint32_t r1 = mt_port(), r2 = mt_port();
    set_exc(&m, r1, MAC_MSGT_MAKE_SEND, 0x4, 1, 0);
    CHECK_EQ(rc(&m, 3413), 0);
    set_exc(&m, r1, MAC_MSGT_MAKE_SEND, 0x6, 1, 0);
    CHECK_EQ(rc(&m, 3413), 0);
    REQ(&m, MAC_NAME_TASK, 0x3ffe);
    CHECK_EQ(call(&m, 3414), 0u);
    mt_complex(&m, 3414, 460, 32);
    CHECK_EQ(exc_groups(&m, masks, ports, beh, fl), 3u);
    uint32_t m3[3] = { 0x6, 0x17f8, 0x2800 }, p3[3] = { r1, 0, crash }, b3[3] = { 1, 0, 0xa0000004u }, f3[3] = { 0, 0, 1 };
    CHECK_EQ(memcmp(masks, m3, sizeof m3), 0);
    CHECK_EQ(memcmp(ports, p3, sizeof p3), 0);
    CHECK_EQ(memcmp(beh, b3, sizeof b3), 0);
    CHECK_EQ(memcmp(fl, f3, sizeof f3), 0);
    static const struct {
        uint32_t mask, behavior, flavor;
        int32_t ret;
    } sets[] = { { 0x20, 2, 6, 0 },          { 0x20, 0x80000003u, 0, 0 }, { 0x20, 9, 0, 4 }, { 0x20, 2, 99, 4 },
                 { 0x80000000u, 1, 0, 4 },  { 0x40, 2, 1, 0 },           { 0x40, 0x20000001u, 0, 4 }, { 0x40, 2, 0, 0 } };
    for (unsigned i = 0; i < sizeof sets / sizeof *sets; i++) {
        set_exc(&m, r1, MAC_MSGT_MAKE_SEND, sets[i].mask, sets[i].behavior, sets[i].flavor);
        CHECK_EQ(rc(&m, 3413), sets[i].ret);
    }
    uint32_t u = mt_urefs(r1);
    REQ(&m, MAC_NAME_TASK, 0x3ffe);
    CHECK_EQ(call(&m, 3414), 0u);
    mt_complex(&m, 3414, 484, 32);
    CHECK_EQ(exc_groups(&m, masks, ports, beh, fl), 5u);
    uint32_t m5[5] = { 0x6, 0x1798, 0x20, 0x40, 0x2800 }, p5[5] = { r1, 0, r1, r1, crash };
    uint32_t b5[5] = { 1, 0, 0x80000003u, 2, 0xa0000004u }, f5[5] = { 0, 0, 0, 0, 1 };
    CHECK_EQ(memcmp(masks, m5, sizeof m5), 0);
    CHECK_EQ(memcmp(ports, p5, sizeof p5), 0);
    CHECK_EQ(memcmp(beh, b5, sizeof b5), 0);
    CHECK_EQ(memcmp(fl, f5, sizeof f5), 0);
    CHECK_EQ(mt_urefs(r1), u + 3);
    REQ(&m, MAC_NAME_TASK, 0x3ffe);
    CHECK_EQ(rc(&m, 3460), 0);
    CHECK_EQ(W(&m, 4), 140u);
    CHECK_EQ(W(&m, 36), 5u);
    CHECK_EQ(memcmp(&m.w[10], m5, sizeof m5), 0);
    CHECK(W64(&m, 60) != 0);
    CHECK_EQ(W64(&m, 68), 0u);
    CHECK_EQ(W64(&m, 60), W64(&m, 76));
    CHECK_EQ(W64(&m, 60), W64(&m, 84));
    CHECK(W64(&m, 92) != 0 && W64(&m, 92) != W64(&m, 60));
    CHECK_EQ(memcmp(&m.w[25], b5, sizeof b5), 0);
    CHECK_EQ(memcmp(&m.w[30], f5, sizeof f5), 0);
    set_exc(&m, r2, MAC_MSGT_MAKE_SEND, 0x28, 1, 0);
    CHECK_EQ(call(&m, 3415), 0u);
    mt_complex(&m, 3415, 448, 32);
    CHECK_EQ(exc_groups(&m, masks, ports, beh, fl), 2u);
    CHECK_EQ(masks[0], 0x8u);
    CHECK_EQ(ports[0], 0u);
    CHECK_EQ(beh[0], 0u);
    CHECK_EQ(masks[1], 0x20u);
    CHECK_EQ(ports[1], r1);
    CHECK_EQ(beh[1], 0x80000003u);
    REQ(&m, MAC_NAME_TASK, 0x3ffe);
    CHECK_EQ(call(&m, 3414), 0u);
    CHECK_EQ(exc_groups(&m, masks, ports, beh, fl), 5u);
    uint32_t m6[5] = { 0x6, 0x28, 0x1790, 0x40, 0x2800 }, p6[5] = { r1, r2, 0, r1, crash }, b6[5] = { 1, 1, 0, 2, 0xa0000004u };
    CHECK_EQ(memcmp(masks, m6, sizeof m6), 0);
    CHECK_EQ(memcmp(ports, p6, sizeof p6), 0);
    CHECK_EQ(memcmp(beh, b6, sizeof b6), 0);
    set_exc(&m, 0, MAC_MSGT_COPY_SEND, 0x3ffe, 1, 0);
    CHECK_EQ(rc(&m, 3413), 0);
    REQ(&m, MAC_NAME_TASK, 0x3ffe);
    CHECK_EQ(call(&m, 3414), 0u);
    mt_complex(&m, 3414, 436, 32);
    CHECK_EQ(exc_groups(&m, masks, ports, beh, fl), 1u);
    CHECK_EQ(masks[0], 0x3ffeu);
    CHECK_EQ(ports[0], 0u);
    CHECK_EQ(beh[0], 1u);
    CHECK_EQ(fl[0], 0u);
}

TEST(task_policies_take_the_roles_and_tiers_a_process_may_set)
{
    fresh();
    msg m;
    static const int32_t get[] = { 4, 0, 4, 0, 2, 4, 4, 4, 0, 0, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4 };
    for (unsigned f = 0; f < sizeof get / sizeof *get; f++)
        for (uint32_t def = 0; def < 2; def++) {
            REQ(&m, MAC_NAME_TASK, f, 16, def);
            CHECK_EQ(rc(&m, 3421), get[f]);
            if (!get[f]) {
                CHECK_EQ(W(&m, 4), 108u);
                CHECK_EQ(W(&m, 36), 16u);
                CHECK_EQ(W(&m, 104), def);
            }
        }
    static const struct {
        uint32_t flavor, cnt, a, b;
        int32_t ret;
    } set[] = {
        { 1, 1, 5, 0, 4 }, { 1, 1, 1, 0, 0 }, { 1, 1, 0, 0, 4 }, { 1, 1, 99, 0, 4 }, { 1, 0, 0, 0, 4 },
        { 9, 2, 0, 0, 0 }, { 9, 2, 5, 5, 4 }, { 4, 2, 0, 0, 4 }, { 5, 2, 0, 0, 4 },  { 8, 2, 0, 0, 0 },
        { 12, 2, 0, 0, 4 }, { 99, 1, 0, 0, 4 },
    };
    for (unsigned i = 0; i < sizeof set / sizeof *set; i++) {
        uint32_t v[4] = { set[i].flavor, set[i].cnt, set[i].a, set[i].b };
        mt_body(&m, MAC_NAME_TASK, v, 2 + set[i].cnt);
        CHECK_EQ(rc(&m, 3420), set[i].ret);
    }
    REQ(&m, MAC_NAME_TASK, 1, 16, 0);
    CHECK_EQ(rc(&m, 3421), 0);
    CHECK_EQ(W(&m, 40), 1u);
    REQ(&m, MAC_NAME_TASK, 1, 16, 1);
    CHECK_EQ(rc(&m, 3421), 0);
    CHECK_EQ(W(&m, 40), 0u);
    REQ(&m, MAC_NAME_TASK, 1, 0, 0);
    CHECK_EQ(rc(&m, 3421), 4);
}

TEST(the_rest_of_the_task_routines_answer_as_the_mac_does)
{
    fresh();
    msg m;
    static const struct {
        int32_t id;
        uint32_t n;
        uint32_t v[4];
        int32_t ret;
    } simple[] = {
        { 3408, 0, { 0 }, 5 },       { 3401, 0, { 0 }, 5 },          { 3406, 3, { 1, 1, 0 }, 4 },
        { 3433, 2, { 6, 68 }, 4 },   { 3434, 2, { 15, 0 }, 4 },      { 3435, 1, { 0 }, 8 },
        { 3437, 0, { 0 }, 4 },       { 3452, 0, { 0 }, 0 },          { 3453, 1, { 0 }, 0 },
        { 3455, 0, { 0 }, 0 },       { 3451, 2, { 1, 4 }, 0 },       { 3448, 1, { 1 }, 46 },
        { 3449, 0, { 0 }, 46 },      { 3446, 0, { 0 }, 46 },         { 3462, 1, { 0 }, 46 },
        { 3416, 2, { 1, 0 }, MT_MIG_BAD_ID }, { 3423, 0, { 0 }, MT_MIG_BAD_ID }, { 3428, 0, { 0 }, MT_MIG_BAD_ID },
        { 3430, 1, { 0 }, MT_MIG_BAD_ID }, { 3431, 0, { 0 }, MT_MIG_BAD_ID }, { 3454, 0, { 0 }, MT_MIG_BAD_ID },
        { 3466, 0, { 0 }, MT_MIG_BAD_ID }, { 3412, 2, { 6, 0 }, 4 },
    };
    for (unsigned i = 0; i < sizeof simple / sizeof *simple; i++) {
        if (simple[i].n)
            mt_body(&m, MAC_NAME_TASK, simple[i].v, simple[i].n);
        else
            EMPTY(&m, MAC_NAME_TASK);
        CHECK_EQ(rc(&m, simple[i].id), simple[i].ret);
    }
    EMPTY(&m, MAC_NAME_TASK);
    CHECK_EQ(rc(&m, 3455), 0);
    CHECK_EQ(W(&m, 36), 1u);
    EMPTY(&m, MAC_NAME_THREAD);
    CHECK_EQ(rc(&m, 3455), 4);
    EMPTY(&m, MAC_NAME_TASK);
    CHECK_EQ(rc(&m, 3438), 0);
    CHECK_EQ(W(&m, 4), 308u);
    EMPTY(&m, MAC_NAME_TASK);
    CHECK_EQ(rc(&m, 3452), 0);
    CHECK_EQ(W(&m, 4), 40u);
    REQ(&m, MAC_NAME_TASK, 0);
    CHECK_EQ(call(&m, 3439), 0u);
    mt_complex(&m, 3439, 40, 1);
    CHECK_EQ(W(&m, 28), 0u);
    PORT_REQ(&m, MAC_NAME_TASK, 0, MAC_MSGT_COPY_SEND, NULL, 0);
    CHECK_EQ(rc(&m, 3440), 0);
    PORT_REQ(&m, MAC_NAME_TASK, MAC_NAME_TASK, MAC_MSGT_COPY_SEND, NULL, 0);
    CHECK_EQ(rc(&m, 3443), 4);
    PORT_REQ(&m, MAC_NAME_TASK, MAC_NAME_TASK, MAC_MSGT_COPY_SEND, NULL, 0);
    CHECK_EQ(rc(&m, 3450), 4);
    PORT_REQ(&m, MAC_NAME_TASK, 0, MAC_MSGT_COPY_SEND, NULL, 0);
    CHECK_EQ(rc(&m, 3461), 46);
    PORT_REQ(&m, MAC_NAME_TASK, 0, MAC_MSGT_COPY_SEND, NULL, 0);
    CHECK_EQ(rc(&m, 3464), 4);
    uint32_t four[4] = { 0, 0, 0, 0 };
    PORT_REQ(&m, MAC_NAME_TASK, 0, MAC_MSGT_COPY_SEND, four, 4);
    CHECK_EQ(rc(&m, 3465), 0);
    memset(&m, 0, sizeof m);
    m.dest = MAC_NAME_TASK;
    m.complex = true;
    uint32_t c[9] = { 1, 0, 0, 0x02130000u, 0, 0, 1, 0, 0 };
    memcpy(&m.w[6], c, sizeof c);
    m.len = 60;
    CHECK_EQ(rc(&m, 3400), MT_MIG_BAD_ID);
    memset(&m, 0, sizeof m);
    m.dest = MAC_NAME_TASK;
    m.complex = true;
    uint32_t v[9] = { 1, 0, 0, 0x01000000u, 0, 0, 1, 0, 0 };
    memcpy(&m.w[6], v, sizeof v);
    m.len = 60;
    CHECK_EQ(rc(&m, 3426), MT_MIG_BAD_ID);
}

TEST(dyld_image_registration_checks_the_array_against_its_count)
{
    fresh();
    uint64_t at = mt_scratch() + 0x3000;
    msg m;
    static const struct {
        int32_t id;
        uint32_t size, cnt;
        int32_t ret;
    } cases[] = { { 3444, 40, 1, 0 }, { 3445, 40, 1, 0 }, { 3444, 0, 0, 1 }, { 3444, 40, 2, MT_MIG_TYPE_ERROR },
                  { 3444, 80, 2, 0 } };
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++) {
        memset(&m, 0, sizeof m);
        m.dest = MAC_NAME_TASK;
        m.complex = true;
        uint32_t d[8] = { 1, (uint32_t)at, (uint32_t)(at >> 32), 0x01000000u, cases[i].size, 0, 1, cases[i].cnt };
        memcpy(&m.w[6], d, sizeof d);
        m.len = 56;
        CHECK_EQ(rc(&m, cases[i].id), cases[i].ret);
    }
    uint32_t sc[14] = { 0, 1 };
    mt_body(&m, MAC_NAME_TASK, sc + 2, 12);
    CHECK_EQ(rc(&m, 3447), 0);
}

TEST(dyld_notify_ports_and_the_identity_token)
{
    fresh();
    msg m;
    uint32_t r1 = mt_port();
    PORT_REQ(&m, MAC_NAME_TASK, 0, MAC_MSGT_COPY_SEND, NULL, 0);
    CHECK_EQ(rc(&m, 3456), 17);
    PORT_REQ(&m, MAC_NAME_TASK, r1, MAC_MSGT_MAKE_SEND, NULL, 0);
    CHECK_EQ(rc(&m, 3456), 0);
    REQ(&m, MAC_NAME_TASK, r1);
    CHECK_EQ(rc(&m, 3459), 0);
    EMPTY(&m, MAC_NAME_TASK);
    CHECK_EQ(call(&m, 3457), 0u);
    mt_complex(&m, 3457, 40, 1);
    uint32_t tok = W(&m, 28);
    CHECK(tok != 0);
    REQ(&m, tok, 0);
    CHECK_EQ(call(&m, 3458), 0u);
    mt_complex(&m, 3458, 40, 1);
    CHECK_EQ(W(&m, 28), MAC_NAME_TASK);
    for (uint32_t f = 1; f < 4; f++) {
        REQ(&m, tok, f);
        CHECK_EQ(call(&m, 3458), 0u);
        mt_complex(&m, 3458, 40, 1);
        CHECK(W(&m, 28) != 0 && W(&m, 28) != MAC_NAME_TASK);
    }
    REQ(&m, tok, 9);
    CHECK_EQ(rc(&m, 3458), 4);
}

TEST(semaphore_destroy_takes_the_semaphores_right)
{
    fresh();
    msg m;
    REQ(&m, MAC_NAME_TASK, 0, 3);
    CHECK_EQ(call(&m, 3418), 0u);
    mt_complex(&m, 3418, 40, 1);
    uint32_t sem = W(&m, 28);
    CHECK_EQ(mac_sem_count(sem), 3);
    PORT_REQ(&m, MAC_NAME_TASK, sem, MAC_MSGT_MOVE_SEND, NULL, 0);
    CHECK_EQ(rc(&m, 3419), 0);
    CHECK_EQ(mt_type(sem), 0xffffffffu);
    PORT_REQ(&m, MAC_NAME_TASK, sem, MAC_MSGT_MOVE_SEND, NULL, 0);
    CHECK_EQ(call(&m, 3419), (uint64_t)MT_SEND_INVALID_RIGHT);
    PORT_REQ(&m, MAC_NAME_TASK, MAC_NAME_TASK, MAC_MSGT_COPY_SEND, NULL, 0);
    CHECK_EQ(rc(&m, 3419), 4);
    PORT_REQ(&m, MAC_NAME_TASK, 0, MAC_MSGT_COPY_SEND, NULL, 0);
    CHECK_EQ(rc(&m, 3419), 4);
}

TEST(task_suspend_counts_and_resume_takes_them_back)
{
    fresh();
    msg m;
    EMPTY(&m, MAC_NAME_TASK);
    CHECK_EQ(rc(&m, 3407), 0);
    REQ(&m, MAC_NAME_TASK, 4, 8);
    CHECK_EQ(rc(&m, 3405), 0);
    CHECK_EQ(W(&m, 40), 1u);
    EMPTY(&m, MAC_NAME_TASK);
    CHECK_EQ(rc(&m, 3408), 0);
    EMPTY(&m, MAC_NAME_TASK);
    CHECK_EQ(rc(&m, 3408), 5);
}
