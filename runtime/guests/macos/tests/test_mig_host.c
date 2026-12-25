/**
 * @file test_mig_host.c
 * @brief The mach_host (200 to 235), processor (3000 to 3005), processor_set (4000 to 4010), clock (1000 to 1002),
 * clock_priv (1200, 1201) and semaphore (617200 to 617206) MIG routines sent with mach_msg2, against what the Mac
 * answers an ordinary arm64 process (oracle host1.c, host2.c and timer1.c on Mac14,3, macOS 26.4.1).
 */
#include "mhost.h"
#include "mig_test.h"

static uint64_t call(msg *m, int32_t id) { return mt_send(NULL, m, id, sizeof m->w); }

static int32_t rc(msg *m, int32_t id)
{
    EXPECT(call(m, id), 0u);
    return mt_simple(m, id, 0x1200u);
}

static bool fresh(void)
{
    mac_ipc_reset();
    return mt_scratch() != 0;
}

#define FRESH() CHECK(fresh())

/** @brief host_info(flavor, count): the return code, and the count and first words when it succeeds. */
static int32_t host_info(msg *m, int32_t id, uint32_t flavor, uint32_t count)
{
    REQ(m, MAC_NAME_HOST, flavor, count);
    return rc(m, id);
}

/** @brief Receives one message on name within timeout_ns (as a receiver gets it) into out; the mach_msg result. */
static uint32_t receive(uint32_t name, int64_t timeout_ns, mac_msg *out)
{
    mac_rcv r = { .name = name, .size = 4096, .trailer = 8, .timeout_ns = timeout_ns };
    return mac_ipc_msg_receive(&r, out);
}

static uint32_t rd_body(const mac_msg *m, uint32_t off)
{
    uint32_t v = 0;
    memcpy(&v, m->body + off, 4);
    return v;
}

TEST(host_info_answers_each_flavor_and_count_as_the_mac)
{
    FRESH();
    static const struct {
        uint32_t flavor, count;
        int32_t ret;
        uint32_t n;
        uint32_t w[12];
    } want[] = {
        { 0, 68, 4, 0, { 0 } },
        { 1, 68, 0, 12, { 8, 8, 0xe0c54000u, 0x0100000c, 2, 0, 8, 8, 8, 8, 0, 2 } },
        { 2, 68, 4, 0, { 0 } },
        { 3, 68, 0, 2, { 10, 10 } },
        { 4, 68, 4, 0, { 0 } },
        { 5, 68, 0, 8, { 0x50, 0x50, 0x40, 0x1f, 0, 0, 0, 0x4f } },
        { 6, 68, 4, 0, { 0 } },
        { 7, 68, 0, 0, { 0 } },
        { 8, 68, 0, 0, { 0 } },
        { 9, 68, 0, 68, { 0 } },
        { 10, 68, 46, 0, { 0 } },
        { 11, 68, 0, 1, { 0 } },
        { 12, 68, 0, 2, { 0x0100000c, 2 } },
        { 13, 68, 4, 0, { 0 } },
        { 99, 68, 4, 0, { 0 } },
        { 1, 4, 5, 0, { 0 } },
        { 1, 5, 0, 5, { 8, 8, 0xe0c54000u, 0x0100000c, 2 } },
        { 1, 11, 0, 5, { 8, 8, 0xe0c54000u, 0x0100000c, 2 } },
        { 1, 69, 0, 12, { 8, 8, 0xe0c54000u, 0x0100000c, 2, 0, 8, 8, 8, 8, 0, 2 } },
        { 3, 1, 5, 0, { 0 } },
        { 3, 2, 0, 2, { 10, 10 } },
        { 4, 4, 4, 0, { 0 } },
        { 5, 7, 5, 0, { 0 } },
        { 8, 3, 0, 0, { 0 } },
        { 9, 0, 5, 0, { 0 } },
        { 9, 67, 5, 0, { 0 } },
        { 11, 0, 5, 0, { 0 } },
        { 11, 2, 0, 1, { 0 } },
        { 12, 1, 5, 0, { 0 } },
        { 12, 2, 0, 2, { 0x0100000c, 2 } },
    };
    msg m;
    for (unsigned i = 0; i < sizeof want / sizeof *want; i++) {
        CHECK_EQ(host_info(&m, 200, want[i].flavor, want[i].count), want[i].ret);
        if (want[i].ret)
            continue;
        CHECK_EQ(W(&m, 4), 40 + 4 * want[i].n);
        CHECK_EQ(W(&m, 36), want[i].n);
        for (uint32_t k = 0; k < want[i].n && k < 12; k++)
            CHECK_EQ(W(&m, 40 + 4 * k), want[i].w[k]);
    }
    REQ(&m, MAC_NAME_TASK, 1, 12);
    CHECK_EQ(rc(&m, 200), 4);
    EMPTY(&m, MAC_NAME_HOST);
    CHECK_EQ(rc(&m, 200), MT_MIG_BAD_ARGUMENTS);
}

TEST(host_kernel_version_and_page_size_are_the_macs)
{
    FRESH();
    static const char version[] =
        "Darwin Kernel Version 25.4.0: Thu Mar 19 19:33:09 PDT 2026; root:xnu-12377.101.15~1/RELEASE_ARM64_T8112";
    msg m;
    EMPTY(&m, MAC_NAME_HOST);
    CHECK_EQ(rc(&m, 201), 0);
    CHECK_EQ(W(&m, 4), 148u);
    CHECK_EQ(W(&m, 36), 0u);
    CHECK_EQ(W(&m, 40), (uint32_t)sizeof version);
    CHECK(memcmp((const uint8_t *)m.w + 44, version, sizeof version) == 0);
    EMPTY(&m, MAC_NAME_HOST);
    CHECK_EQ(rc(&m, 202), 0);
    CHECK_EQ(W(&m, 4), 44u);
    CHECK_EQ(W64(&m, 36), 0x4000u);
}

TEST(host_statistics_counts_and_flavors_follow_the_mac)
{
    FRESH();
    static const struct {
        int32_t id;
        uint32_t flavor, count;
        int32_t ret;
        uint32_t n;
    } want[] = {
        { 216, 0, 68, 4, 0 },  { 216, 1, 68, 0, 6 },   { 216, 2, 68, 0, 15 }, { 216, 3, 68, 0, 4 },  { 216, 4, 68, 4, 0 },
        { 216, 5, 68, 4, 0 },  { 216, 6, 68, 0, 26 },  { 216, 7, 68, 4, 0 },  { 216, 8, 68, 4, 0 },  { 216, 99, 68, 4, 0 },
        { 216, 2, 14, 0, 14 }, { 216, 2, 16, 0, 15 },  { 216, 2, 12, 0, 12 }, { 216, 2, 11, 5, 0 },  { 216, 1, 3, 5, 0 },
        { 216, 3, 3, 5, 0 },   { 216, 6, 25, 0, 12 },  { 216, 6, 21, 0, 12 }, { 219, 0, 256, 4, 0 }, { 219, 1, 256, 0, 6 },
        { 219, 2, 256, 0, 15 }, { 219, 3, 256, 0, 4 }, { 219, 4, 256, 0, 40 }, { 219, 5, 256, 0, 12 },
        { 219, 6, 256, 0, 26 }, { 219, 7, 256, 46, 0 }, { 219, 8, 256, 4, 0 }, { 219, 4, 39, 0, 38 }, { 219, 4, 38, 0, 38 },
        { 219, 4, 37, 0, 24 }, { 219, 4, 24, 0, 24 },  { 219, 4, 23, 5, 0 },  { 219, 4, 16, 5, 0 },  { 219, 5, 11, 5, 0 },
        { 219, 6, 22, 0, 12 }, { 219, 2, 38, 0, 15 },
    };
    msg m;
    for (unsigned i = 0; i < sizeof want / sizeof *want; i++) {
        CHECK_EQ(host_info(&m, want[i].id, want[i].flavor, want[i].count), want[i].ret);
        if (!want[i].ret) {
            CHECK_EQ(W(&m, 36), want[i].n);
            CHECK_EQ(W(&m, 4), 40 + 4 * want[i].n);
        }
    }
    REQ(&m, MAC_NAME_SYSTEM_CLOCK, 1, 6);
    CHECK_EQ(rc(&m, 216), 4);
}

TEST(host_statistics_reads_the_hosts_live_counters)
{
    FRESH();
    double load[3];
    uint64_t ticks[64 * 4];
    mh_vmstat vm;
    bool live = mh_load_avg(load) == 0 && mh_cpu_ticks(ticks, 64) > 0 && mh_vm_stats(&vm) == 0;
    if (!T_PREREQUISITE("host counters (/proc or host_statistics)", live))
        return;
    msg m;
    CHECK_EQ(host_info(&m, 216, 3, 4), 0);
    uint64_t a = (uint64_t)W(&m, 40) + W(&m, 44) + W(&m, 48) + W(&m, 52);
    CHECK(a > 0);
    CHECK_EQ(host_info(&m, 216, 3, 4), 0);
    uint64_t b = (uint64_t)W(&m, 40) + W(&m, 44) + W(&m, 48) + W(&m, 52);
    CHECK(b >= a);
    CHECK_EQ(host_info(&m, 219, 4, 40), 0);
    uint64_t pages = (uint64_t)W(&m, 40) + W(&m, 44) + W(&m, 48) + W(&m, 52);
    CHECK(pages > 0);
    CHECK(pages * 0x4000 <= (uint64_t)1 << 50);
    CHECK_EQ(host_info(&m, 216, 1, 6), 0);
    for (int k = 0; k < 3; k++)
        CHECK(W(&m, 40 + 4 * k) < 1000000);
}

TEST(host_processor_info_gives_eight_cpus_out_of_line)
{
    FRESH();
    msg m;
    REQ(&m, MAC_NAME_HOST, 1);
    CHECK_EQ(call(&m, 204), 0u);
    mt_complex(&m, 204, 60, 1);
    CHECK_EQ(W(&m, 40), 160u);
    CHECK_EQ(W(&m, 52), 8u);
    CHECK_EQ(W(&m, 56), 40u);
    const uint32_t *p = (const uint32_t *)mac_host(W64(&m, 28));
    for (uint32_t i = 0; i < 8; i++) {
        CHECK_EQ(p[5 * i], 0x0100000cu);
        CHECK_EQ(p[5 * i + 1], 2u);
        CHECK_EQ(p[5 * i + 2], 1u);
        CHECK_EQ(p[5 * i + 3], i);
        CHECK_EQ(p[5 * i + 4], i == 0);
    }
    REQ(&m, MAC_NAME_HOST, 2);
    CHECK_EQ(call(&m, 204), 0u);
    mt_complex(&m, 204, 60, 1);
    CHECK_EQ(W(&m, 40), 128u);
    CHECK_EQ(W(&m, 52), 8u);
    CHECK_EQ(W(&m, 56), 32u);
    for (uint32_t f = 0; f <= 4; f += f == 0 ? 3 : 1) {
        REQ(&m, MAC_NAME_HOST, f);
        CHECK_EQ(rc(&m, 204), 5);
    }
}

TEST(host_routines_an_unprivileged_task_is_refused_or_told_nothing)
{
    FRESH();
    static const struct {
        int32_t id;
        int32_t ret;
    } empty[] = { { 207, 46 }, { 209, 5 }, { 214, MT_MIG_BAD_ID }, { 221, 0 }, { 233, 5 }, { 208, MT_MIG_BAD_ID },
                  { 236, MT_MIG_BAD_ID } };
    msg m;
    for (unsigned i = 0; i < sizeof empty / sizeof *empty; i++) {
        EMPTY(&m, MAC_NAME_HOST);
        CHECK_EQ(rc(&m, empty[i].id), empty[i].ret);
    }
    REQ(&m, MAC_NAME_HOST, 0);
    CHECK_EQ(rc(&m, 225), 8);
    REQ(&m, MAC_NAME_HOST, 0);
    CHECK_EQ(rc(&m, 228), 46);
    uint32_t zone[20] = { 0 };
    memcpy(zone, "vm objects", 10);
    mt_body(&m, MAC_NAME_HOST, zone, 20);
    CHECK_EQ(rc(&m, 231), 22);
    EMPTY(&m, MAC_NAME_HOST);
    CHECK_EQ(rc(&m, 232), 22);
    mt_body(&m, MAC_NAME_HOST, zone, 20);
    CHECK_EQ(rc(&m, 234), 5);
    REQ(&m, MAC_NAME_HOST, 0, 0);
    CHECK_EQ(rc(&m, 234), MT_MIG_BAD_ARGUMENTS);
    PORT_REQ(&m, MAC_NAME_HOST, MAC_NAME_HOST, MAC_MSGT_COPY_SEND, (const uint32_t[]){ 0, 0 }, 2);
    CHECK_EQ(rc(&m, 223), MT_MIG_BAD_ID);
    EMPTY(&m, MAC_NAME_HOST);
    CHECK_EQ(call(&m, 218), 0u);
    mt_complex(&m, 218, 56, 1);
    CHECK_EQ(W(&m, 52), 0u);
    EMPTY(&m, MAC_NAME_HOST);
    CHECK_EQ(call(&m, 220), 0u);
    mt_complex(&m, 220, 76, 2);
    CHECK_EQ(W(&m, 68), 0u);
    CHECK_EQ(W(&m, 72), 0u);
    for (int32_t id = 227; id <= 235; id += 8) {
        EMPTY(&m, MAC_NAME_HOST);
        CHECK_EQ(call(&m, id), 0u);
        mt_complex(&m, id, 96, 3);
        CHECK_EQ(W(&m, 84) | W(&m, 88) | W(&m, 92), 0u);
    }
}

TEST(host_get_io_main_and_processor_set_default_give_one_port_each)
{
    FRESH();
    msg m;
    uint32_t got[2][2];
    for (int k = 0; k < 2; k++) {
        EMPTY(&m, MAC_NAME_HOST);
        CHECK_EQ(call(&m, 205), 0u);
        mt_complex(&m, 205, 40, 1);
        CHECK_EQ(W(&m, 36), 0x00110000u);
        got[0][k] = W(&m, 28);
        EMPTY(&m, MAC_NAME_HOST);
        CHECK_EQ(call(&m, 213), 0u);
        mt_complex(&m, 213, 40, 1);
        got[1][k] = W(&m, 28);
    }
    CHECK(got[0][0] != 0);
    CHECK_EQ(got[0][0], got[0][1]);
    CHECK_EQ(got[1][0], got[1][1]);
    CHECK_EQ(mt_urefs(got[1][0]), 2u);
    mac_ko ko = MAC_KO_NONE;
    CHECK_EQ(mac_ipc_kobject_kind(got[1][0], &ko), 0);
    CHECK_EQ(ko, MAC_KO_PSET);
    CHECK_EQ(mac_ipc_kobject_kind(got[0][0], &ko), 0);
    CHECK_EQ(ko, MAC_KO_IOMAIN);
}

TEST(processor_set_info_and_statistics_on_the_name_port)
{
    FRESH();
    msg m;
    EMPTY(&m, MAC_NAME_HOST);
    CHECK_EQ(call(&m, 213), 0u);
    uint32_t ps = W(&m, 28);
    static const struct {
        uint32_t flavor, count;
        int32_t ret;
        uint32_t n, w[2];
    } info[] = { { 0, 5, 4, 0, { 0 } },   { 1, 5, 4, 0, { 0 } },    { 4, 5, 4, 0, { 0 } },    { 5, 5, 0, 2, { 8, 1 } },
                 { 10, 5, 0, 1, { 31 } }, { 11, 5, 0, 1, { 95 } },  { 20, 5, 0, 2, { 31, 1 } }, { 21, 5, 0, 1, { 95 } },
                 { 30, 5, 0, 1, { 31 } }, { 31, 5, 0, 1, { 95 } },  { 99, 5, 4, 0, { 0 } },   { 5, 1, 5, 0, { 0 } },
                 { 5, 2, 0, 2, { 8, 1 } } };
    for (unsigned i = 0; i < sizeof info / sizeof *info; i++) {
        REQ(&m, ps, info[i].flavor, info[i].count);
        CHECK_EQ(call(&m, 4009), 0u);
        if (info[i].ret) {
            CHECK_EQ(mt_simple(&m, 4009, 0x1200u), info[i].ret);
            continue;
        }
        mt_complex(&m, 4009, 52 + 4 * info[i].n, 1);
        CHECK_EQ(W(&m, 28), MAC_NAME_HOST);
        CHECK_EQ(W(&m, 48), info[i].n);
        for (uint32_t k = 0; k < info[i].n; k++)
            CHECK_EQ(W(&m, 52 + 4 * k), info[i].w[k]);
    }
    REQ(&m, ps, 4, 4);
    CHECK_EQ(rc(&m, 4000), 0);
    CHECK_EQ(W(&m, 36), 4u);
    CHECK_EQ(W(&m, 40), 1u);
    CHECK(W(&m, 44) >= 1);
    for (uint32_t f = 0; f < 32; f++) {
        if (f == 4)
            continue;
        REQ(&m, ps, f, 5);
        CHECK_EQ(rc(&m, 4000), 4);
    }
    REQ(&m, ps, 4, 3);
    CHECK_EQ(rc(&m, 4000), 5);
    static const int32_t bad_id[] = { 4001, 4002, 4003, 4004, 4006, 4007, 4008 };
    for (unsigned i = 0; i < sizeof bad_id / sizeof *bad_id; i++) {
        EMPTY(&m, ps);
        CHECK_EQ(rc(&m, bad_id[i]), MT_MIG_BAD_ID);
    }
    EMPTY(&m, ps);
    CHECK_EQ(rc(&m, 4005), 4);
    REQ(&m, ps, 0);
    CHECK_EQ(rc(&m, 4010), 4);
    REQ(&m, MAC_NAME_HOST, 5, 5);
    CHECK_EQ(rc(&m, 4009), 4);
    REQ(&m, MAC_NAME_TASK, 5, 5);
    CHECK_EQ(rc(&m, 4009), 4);
    EMPTY(&m, MAC_NAME_HOST);
    CHECK_EQ(rc(&m, 4005), 4);
}

TEST(processor_routines_without_a_processor_port)
{
    FRESH();
    msg m;
    EMPTY(&m, MAC_NAME_HOST);
    CHECK_EQ(call(&m, 213), 0u);
    uint32_t ps = W(&m, 28);
    static const int32_t ids[] = { 3000, 3001, 3005 };
    for (unsigned i = 0; i < 3; i++) {
        EMPTY(&m, MAC_NAME_HOST);
        CHECK_EQ(rc(&m, ids[i]), 4);
        EMPTY(&m, ps);
        CHECK_EQ(rc(&m, ids[i]), 4);
    }
    REQ(&m, MAC_NAME_HOST, 1, 20);
    CHECK_EQ(rc(&m, 3002), 4);
    REQ(&m, MAC_NAME_HOST, 1, 0);
    CHECK_EQ(rc(&m, 3003), 4);
    PORT_REQ(&m, MAC_NAME_HOST, ps, MAC_MSGT_COPY_SEND, (const uint32_t[]){ 0 }, 1);
    CHECK_EQ(rc(&m, 3004), 5);
}

TEST(memory_object_memory_entry_makes_a_named_entry)
{
    FRESH();
    msg m;
    PORT_REQ(&m, MAC_NAME_HOST, 0, 0, (const uint32_t[]){ 1, 0x4000, 0, 3 }, 4);
    CHECK_EQ(rc(&m, 203), MT_MIG_TYPE_ERROR);
    PORT_REQ(&m, MAC_NAME_HOST, MAC_NAME_HOST, MAC_MSGT_COPY_SEND, (const uint32_t[]){ 0, 0x4000, 0, 3 }, 4);
    CHECK_EQ(rc(&m, 203), 4);
    PORT_REQ(&m, MAC_NAME_HOST, MAC_NAME_HOST, MAC_MSGT_COPY_SEND, (const uint32_t[]){ 1, 0, 0, 3 }, 4);
    CHECK_EQ(rc(&m, 203), 4);
    for (int32_t id = 203; id <= 215; id += 12) {
        PORT_REQ(&m, MAC_NAME_HOST, MAC_NAME_HOST, MAC_MSGT_COPY_SEND, (const uint32_t[]){ 1, 0x1001, 0, 7 }, 4);
        CHECK_EQ(call(&m, id), 0u);
        mt_complex(&m, id, 40, 1);
        uint32_t ent = W(&m, 28);
        mac_ko ko = MAC_KO_NONE;
        CHECK_EQ(mac_ipc_kobject_kind(ent, &ko), 0);
        CHECK_EQ(ko, MAC_KO_MEMENTRY);
        CHECK_EQ(mt_urefs(MAC_NAME_HOST), 1u);
    }
    PORT_REQ(&m, MAC_NAME_HOST, MAC_NAME_HOST, MAC_MSGT_COPY_SEND, (const uint32_t[]){ 1, 0x4000, 0, 0, 3 }, 5);
    CHECK_EQ(rc(&m, 215), MT_MIG_BAD_ARGUMENTS);
}

TEST(host_request_notification_keeps_one_registration_per_port)
{
    FRESH();
    uint32_t p = mt_port(), q = mt_port();
    CHECK(p && q);
    msg m;
    static const struct {
        uint32_t type;
        int32_t ret;
    } want[] = { { 0, 0 }, { 1, 20 }, { 2, 4 }, { 3, 4 }, { 0, 20 } };
    for (unsigned i = 0; i < sizeof want / sizeof *want; i++) {
        PORT_REQ(&m, MAC_NAME_HOST, p, MAC_MSGT_MAKE_SEND_ONCE, &want[i].type, 1);
        CHECK_EQ(rc(&m, 217), want[i].ret);
    }
    PORT_REQ(&m, MAC_NAME_HOST, 0, 0, (const uint32_t[]){ 0 }, 1);
    CHECK_EQ(rc(&m, 217), MT_MIG_TYPE_ERROR);
    PORT_REQ(&m, MAC_NAME_HOST, q, MAC_MSGT_MAKE_SEND_ONCE, (const uint32_t[]){ 1 }, 1);
    CHECK_EQ(rc(&m, 217), 0);
    uint32_t info[10], n = 10;
    CHECK_EQ(mac_ipc_get_attributes(p, 2, info, &n), 0);
    CHECK_EQ(info[5], 5u);
    CHECK_EQ(info[4], 4u);
}

TEST(host_create_mach_voucher_of_an_empty_recipe_is_no_voucher)
{
    FRESH();
    msg m;
    REQ(&m, MAC_NAME_HOST, 0);
    CHECK_EQ(call(&m, 222), 0u);
    mt_complex(&m, 222, 40, 1);
    CHECK_EQ(W(&m, 28), 0u);
    REQ(&m, MAC_NAME_HOST, 16, 0, 0, 0, 0);
    CHECK_EQ(rc(&m, 222), 4);
}

TEST(clock_attributes_and_the_privileged_clock_routines)
{
    FRESH();
    static const struct {
        uint32_t flavor;
        int32_t ret;
        uint32_t sys, cal;
    } want[] = { { 0, 18, 0, 0 },
                 { 1, 0, 10000000, 10000000 },
                 { 2, 18, 0, 0 },
                 { 3, 0, 10000000, 0 },
                 { 4, 0, 10000000, 0 },
                 { 5, 0, 10000000, 0 },
                 { 6, 18, 0, 0 } };
    msg m;
    for (unsigned i = 0; i < sizeof want / sizeof *want; i++) {
        for (int c = 0; c < 2; c++) {
            REQ(&m, c ? MAC_NAME_CALENDAR_CLOCK : MAC_NAME_SYSTEM_CLOCK, want[i].flavor, 1);
            CHECK_EQ(rc(&m, 1001), want[i].ret);
            if (want[i].ret)
                continue;
            CHECK_EQ(W(&m, 4), 44u);
            CHECK_EQ(W(&m, 36), 1u);
            CHECK_EQ(W(&m, 40), c ? want[i].cal : want[i].sys);
        }
    }
    REQ(&m, MAC_NAME_SYSTEM_CLOCK, 1, 2);
    CHECK_EQ(rc(&m, 1001), 0);
    REQ(&m, MAC_NAME_SYSTEM_CLOCK, 1, 0);
    CHECK_EQ(rc(&m, 1001), 5);
    REQ(&m, MAC_NAME_HOST, 1, 1);
    CHECK_EQ(rc(&m, 1001), 4);
    EMPTY(&m, MAC_NAME_TASK);
    CHECK_EQ(rc(&m, 1000), 4);
    REQ(&m, MAC_NAME_HOST, 0);
    CHECK_EQ(rc(&m, 1000), MT_MIG_BAD_ARGUMENTS);
    const uint32_t ports[] = { MAC_NAME_SYSTEM_CLOCK, MAC_NAME_CALENDAR_CLOCK, MAC_NAME_HOST };
    for (int c = 0; c < 3; c++) {
        REQ(&m, ports[c], 1, 0);
        CHECK_EQ(rc(&m, 1200), MT_MIG_BAD_ID);
        REQ(&m, ports[c], 1, 1, 0);
        CHECK_EQ(rc(&m, 1201), MT_MIG_BAD_ID);
    }
    REQ(&m, MAC_NAME_SYSTEM_CLOCK, 1, 12);
    CHECK_EQ(rc(&m, 200), 4);
}

static uint64_t now_ns(void) { return rl_clock_ns(); }

TEST(clock_alarm_replies_to_the_alarm_port_at_the_time)
{
    FRESH();
    uint32_t ap = 0;
    CHECK_EQ(mac_ipc_allocate(MAC_RIGHT_RECEIVE, &ap), 0);
    msg m;
    PORT_REQ(&m, MAC_NAME_CALENDAR_CLOCK, ap, MAC_MSGT_MAKE_SEND_ONCE, (const uint32_t[]){ 1, 0, 1000 }, 3);
    CHECK_EQ(rc(&m, 1002), 5);
    PORT_REQ(&m, MAC_NAME_SYSTEM_CLOCK, 0, 0, (const uint32_t[]){ 1, 0, 1000 }, 3);
    CHECK_EQ(rc(&m, 1002), 20);
    mac_msg r;
    CHECK_EQ(receive(ap, 0, &r), 0u);
    CHECK_EQ(r.id, 71);
    mac_msg_release(&r);
    static const struct {
        uint32_t type, sec, nsec;
        uint32_t code;
    } now[] = { { 4, 0, 1000, 18 }, { 1, 0, 1000000000, 18 }, { 0, 1, 0, 0 } };
    for (unsigned i = 0; i < 3; i++) {
        PORT_REQ(&m, MAC_NAME_SYSTEM_CLOCK, ap, MAC_MSGT_MAKE_SEND_ONCE, (const uint32_t[]){ now[i].type, now[i].sec, now[i].nsec },
                 3);
        CHECK_EQ(rc(&m, 1002), 0);
        CHECK_EQ(receive(ap, 0, &r), 0u);
        CHECK_EQ(r.bits, 0x1200u);
        CHECK_EQ(r.size, 48u);
        CHECK_EQ(r.remote, 0u);
        CHECK_EQ(r.local, ap);
        CHECK_EQ(r.id, 3125107);
        CHECK_EQ(rd_body(&r, 4), 1u);
        CHECK_EQ(rd_body(&r, 8), now[i].code);
        CHECK_EQ(rd_body(&r, 12), now[i].type);
        mac_msg_release(&r);
    }
    uint64_t t0 = now_ns();
    PORT_REQ(&m, MAC_NAME_SYSTEM_CLOCK, ap, MAC_MSGT_MAKE_SEND, (const uint32_t[]){ 1, 0, 20000000 }, 3);
    CHECK_EQ(rc(&m, 1002), 0);
    CHECK_EQ(receive(ap, 2000000000, &r), 0u);
    CHECK(now_ns() - t0 >= 20000000);
    CHECK_EQ(r.bits, 0x1100u);
    CHECK_EQ(rd_body(&r, 8), 0u);
    CHECK_EQ(rd_body(&r, 12), 1u);
    mac_msg_release(&r);
}

TEST(semaphore_routines_have_no_mig_server_on_the_mac)
{
    FRESH();
    uint32_t s = mac_sem_create(1), s2 = mac_sem_create(0);
    CHECK(s && s2);
    msg m;
    for (int32_t id = 617200; id <= 617207; id++) {
        EMPTY(&m, s);
        CHECK_EQ(rc(&m, id), MT_MIG_BAD_ID);
    }
    PORT_REQ(&m, s, s2, MAC_MSGT_COPY_SEND, NULL, 0);
    CHECK_EQ(rc(&m, 617205), MT_MIG_BAD_ID);
    EMPTY(&m, MAC_NAME_HOST);
    CHECK_EQ(rc(&m, 617200), MT_MIG_BAD_ID);
    CHECK_EQ(mac_sem_count(s), 1);
    CHECK_EQ(mt_urefs(s2), 1u);
}
