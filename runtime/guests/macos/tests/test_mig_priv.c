/**
 * @file test_mig_priv.c
 * @brief The host_priv (400 to 425), host_security (600, 601), task_access (27000 to 27002) and mach_eventlink
 * (716200 to 716203) routines and mach_host's kernel lists (218, 220, 227, 235), against what the Mac answers an
 * ordinary arm64 process (oracle priv1.c, misc2.c, kext1.c, kext2.c, eventlink1.c and eventlink2.c on Mac14,3, macOS
 * 26.4.1).
 */
#include "mig_test.h"
#include "mig_zones.h"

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

/** @brief A complex request: one 12-byte port descriptor (name, disposition), then the NDR and n words. */
static void port_req(msg *m, uint32_t dest, uint32_t name, uint32_t disp, const uint32_t *v, uint32_t n)
{
    PORT_REQ(m, dest, name, disp, v, n);
}

TEST(host_priv_routines_answer_an_unprivileged_task_as_the_mac)
{
    FRESH();
    uint32_t user = mt_port();
    static const uint32_t dests[] = { MAC_NAME_HOST, MAC_NAME_TASK, MAC_NAME_THREAD };
    for (unsigned d = 0; d < 3; d++) {
        uint32_t D = dests[d];
        msg m;
        EMPTY(&m, D);
        CHECK_EQ(rc(&m, 400), 22);
        REQ(&m, D, 0x1000);
        CHECK_EQ(rc(&m, 401), 22);
        REQ(&m, D, 2, 12);
        CHECK_EQ(rc(&m, 402), 22);
        port_req(&m, D, user, MAC_MSGT_MAKE_SEND, (const uint32_t[]){ 0 }, 1);
        CHECK_EQ(rc(&m, 403), 22);
        port_req(&m, D, MAC_NAME_TASK, MAC_MSGT_COPY_SEND, (const uint32_t[]){ 0, 0, 0x4000, 0, 1 }, 5);
        CHECK_EQ(rc(&m, 404), 22);
        port_req(&m, D, MAC_NAME_THREAD, MAC_MSGT_COPY_SEND, (const uint32_t[]){ 1 }, 1);
        CHECK_EQ(rc(&m, 405), 46);
        port_req(&m, D, MAC_NAME_TASK, MAC_MSGT_COPY_SEND, (const uint32_t[]){ 0, 0, 0x4000, 0, 1 }, 5);
        CHECK_EQ(rc(&m, 406), MT_MIG_BAD_ID);
        EMPTY(&m, D);
        CHECK_EQ(rc(&m, 407), 4);
        REQ(&m, D, 0);
        CHECK_EQ(rc(&m, 408), MT_MIG_BAD_ID);
        for (int32_t id = 409; id <= 411; id++) {
            REQ(&m, D, 1);
            CHECK_EQ(rc(&m, id), MT_MIG_BAD_ID);
        }
        for (uint32_t w = 0; w <= 30; w++) {
            REQ(&m, D, 0, w);
            CHECK_EQ(rc(&m, 412), 4);
        }
        REQ(&m, D, 0);
        CHECK_EQ(rc(&m, 412), MT_MIG_BAD_ARGUMENTS);
        port_req(&m, D, user, MAC_MSGT_MAKE_SEND, (const uint32_t[]){ 9 }, 1);
        CHECK_EQ(rc(&m, 413), 4);
        port_req(&m, D, user, MAC_MSGT_MAKE_SEND, (const uint32_t[]){ 2, 1, 0 }, 3);
        CHECK_EQ(rc(&m, 414), 4);
        REQ(&m, D, 2);
        CHECK_EQ(rc(&m, 415), 4);
        port_req(&m, D, user, MAC_MSGT_MAKE_SEND, (const uint32_t[]){ 2, 1, 0 }, 3);
        CHECK_EQ(rc(&m, 416), 4);
        port_req(&m, D, MAC_NAME_TASK, MAC_MSGT_COPY_SEND, (const uint32_t[]){ 0, 0, 0x4000, 0, 1 }, 5);
        CHECK_EQ(rc(&m, 418), 22);
        EMPTY(&m, D);
        CHECK_EQ(rc(&m, 419), 4);
        port_req(&m, D, user, MAC_MSGT_MAKE_SEND, NULL, 0);
        CHECK_EQ(rc(&m, 420), 4);
        port_req(&m, D, user, MAC_MSGT_MAKE_SEND, NULL, 0);
        CHECK_EQ(rc(&m, 423), 4);
        EMPTY(&m, D);
        CHECK_EQ(rc(&m, 424), 4);
        static const int32_t gone[] = { 417, 421, 422, 426, 600, 601, 27000, 27001, 27002 };
        for (unsigned i = 0; i < sizeof gone / sizeof *gone; i++) {
            EMPTY(&m, D);
            CHECK_EQ(rc(&m, gone[i]), MT_MIG_BAD_ID);
        }
        REQ(&m, D, 1, 20, 1);
        CHECK_EQ(rc(&m, 27000), MT_MIG_BAD_ID);
    }
    CHECK_EQ(mt_urefs(user), 1u);
    msg m;
    REQ(&m, MAC_NAME_HOST, 5);
    CHECK_EQ(rc(&m, 400), MT_MIG_BAD_ARGUMENTS);
    EMPTY(&m, MAC_NAME_HOST);
    CHECK_EQ(rc(&m, 401), MT_MIG_BAD_ARGUMENTS);
    REQ(&m, MAC_NAME_HOST, 0, 0, 0);
    CHECK_EQ(rc(&m, 403), MT_MIG_BAD_ARGUMENTS);
}

/** @brief kext_request with the n request bytes s and user_log_flags flags: the reply's OSKext result and log. */
static int32_t kext(const void *s, uint32_t n, uint32_t flags, char *log)
{
    uint64_t at = mt_scratch() + 0x3000;
    memcpy(mac_host(at), s, n);
    msg m;
    memset(&m, 0, sizeof m);
    m.dest = MAC_NAME_HOST;
    m.complex = true;
    m.w[6] = 1;
    m.w[7] = (uint32_t)at;
    m.w[8] = (uint32_t)(at >> 32);
    m.w[9] = 1u << 24 | 1u << 8;
    m.w[10] = n;
    m.w[12] = 1;
    m.w[13] = flags;
    m.w[14] = n;
    m.len = 60;
    if (call(&m, 425) || !(W(&m, 0) & 0x80000000u))
        return (int32_t)W(&m, 32);
    mt_complex(&m, 425, 80, 2);
    EXPECT(W(&m, 40), 0u);
    EXPECT(W64(&m, 28), 0u);
    uint32_t ln = W(&m, 56);
    EXPECT(W(&m, 72), ln);
    if (log) {
        memcpy(log, mac_host(W64(&m, 44)), ln);
        log[ln] = 0;
    }
    return (int32_t)W(&m, 76);
}

TEST(kext_request_parses_the_request_as_oskext_answers_a_task)
{
    FRESH();
    char log[1024];
    CHECK_EQ(kext("", 0, 0, NULL), 5);
    CHECK_EQ(kext("<", 1, 0, log), (int32_t)0xdc008007);
    CHECK_EQ(strcmp(log, "<array ID=\"0\"></array>"), 0);
    CHECK_EQ(kext("<", 1, 1, log), (int32_t)0xdc008007);
    CHECK(strstr(log, "Invalid request from user space (not nul-terminated).") != NULL);
    CHECK(strstr(log, "<integer size=\"32\" ID=\"2\">0x49</integer>") != NULL);
    static const char dict[] = "<dict></dict>";
    CHECK_EQ(kext(dict, sizeof dict, 0, log), (int32_t)0xdc008005);
    CHECK_EQ(kext(dict, sizeof dict, 1, log), (int32_t)0xdc008005);
    CHECK_EQ(strlen(log) + 1, 187u);
    CHECK(strstr(log, "Recieved kext request from user space with no predicate.") != NULL);
    CHECK_EQ(kext(dict, sizeof dict, 0x10, log), (int32_t)0xdc008005);
    CHECK_EQ(strcmp(log, "<array ID=\"0\"><array ID=\"1\"></array><array ID=\"2\"></array></array>"), 0);
    CHECK_EQ(kext(dict, sizeof dict, 0xffffffffu, log), (int32_t)0xdc008005);
    CHECK_EQ(strlen(log) + 1, 303u);
    static const char zeros[16] = { 0 };
    CHECK_EQ(kext(zeros, 16, 1, log), (int32_t)0xdc008008);
    CHECK_EQ(strlen(log) + 1, 232u);
    static const char bad[] = "<dict>";
    CHECK_EQ(kext(bad, sizeof bad, 1, log), (int32_t)0xdc008008);
    CHECK_EQ(strlen(log) + 1, 220u);
    static const char arr[] = "<array></array>";
    CHECK_EQ(kext(arr, sizeof arr, 1, log), (int32_t)0xdc008008);
    CHECK_EQ(strlen(log) + 1, 193u);
    static const char pred[] = "<dict><key>Kext Request Predicate</key><string>Load</string></dict>";
    CHECK_EQ(kext(pred, sizeof pred, 1, log), (int32_t)0xdc008005);
    CHECK_EQ(strlen(log) + 1, 67u);
}

TEST(kernel_lists_carry_the_macs_names_with_relifts_counts)
{
    FRESH();
    msg m;
    EMPTY(&m, MAC_NAME_HOST);
    CHECK_EQ(call(&m, 218), 0u);
    mt_complex(&m, 218, 56, 1);
    CHECK_EQ(W(&m, 52), 378u);
    CHECK_EQ(W(&m, 40), 378u * 264);
    const uint8_t *lg = mac_host(W64(&m, 28));
    CHECK_EQ(strcmp((const char *)lg, "VM pages radix"), 0);
    uint8_t zero[200] = { 0 };
    CHECK_EQ(memcmp(lg + 64, zero, 200), 0);
    EMPTY(&m, MAC_NAME_HOST);
    CHECK_EQ(call(&m, 220), 0u);
    mt_complex(&m, 220, 76, 2);
    CHECK_EQ(W(&m, 68), 291u);
    CHECK_EQ(W(&m, 72), 291u);
    const char *zn = (const char *)mac_host(W64(&m, 28));
    const uint8_t *zi = mac_host(W64(&m, 44));
    CHECK_EQ(strcmp(zn, "vm.permanent"), 0);
    CHECK_EQ(strcmp(zn + 80 * 290, "compressor_segment"), 0);
    uint64_t es = 0;
    memcpy(&es, zi + 64 * 2 + 24, 8);
    CHECK_EQ(es, 56u);
    memcpy(&es, zi + 64 * 2, 8);
    CHECK_EQ(es, 0u);
    for (int32_t id = 227; id <= 235; id += 8) {
        EMPTY(&m, MAC_NAME_HOST);
        CHECK_EQ(call(&m, id), 0u);
        mt_complex(&m, id, 96, 3);
        CHECK_EQ(W(&m, 84), 291u);
        CHECK_EQ(W(&m, 92), 380u);
        const uint8_t *mi = mac_host(W64(&m, 60));
        uint64_t flags = 0, site = 0;
        memcpy(&flags, mi + 176, 8);
        memcpy(&site, mi + 176 + 8, 8);
        CHECK_EQ(flags, 1280u);
        CHECK_EQ(site, 1u);
        CHECK_EQ(strcmp((const char *)mi + 176 + 96, "VM_KERN_MEMORY_OSFMK"), 0);
        memcpy(&flags, mi + 176 * 375, 8);
        CHECK_EQ(flags, 1283u);
        CHECK_EQ(memcmp(mi + 176 + 16, zero, 48), 0);
    }
    EMPTY(&m, MAC_NAME_TASK);
    CHECK_EQ(rc(&m, 218), 22);
    EMPTY(&m, MAC_NAME_TASK);
    CHECK_EQ(rc(&m, 220), 22);
}

/** @brief mach_eventlink_create on dest with option: the return code; the pair's names into el. */
static int32_t el_create(uint32_t dest, uint32_t option, uint32_t el[2])
{
    msg m;
    REQ(&m, dest, option);
    EXPECT(call(&m, 716200), 0u);
    if (!(W(&m, 0) & 0x80000000u))
        return mt_simple(&m, 716200, 0x1200u);
    mt_complex(&m, 716200, 52, 2);
    el[0] = W(&m, 28);
    el[1] = W(&m, 40);
    EXPECT(W(&m, 36) >> 16, MAC_MSGT_MOVE_SEND);
    return 0;
}

static int32_t el_assoc(uint32_t el, uint32_t thread, uint32_t addr, uint32_t option)
{
    msg m;
    PORT_REQ(&m, el, thread, MAC_MSGT_COPY_SEND, (const uint32_t[]){ addr, 0, addr ? 1 : 0, 0, 0, 0, 0, 0, option }, 9);
    return rc(&m, 716202);
}

static int32_t el_disassoc(uint32_t el, uint32_t option)
{
    msg m;
    REQ(&m, el, option);
    return rc(&m, 716203);
}

static int32_t el_destroy(uint32_t el)
{
    msg m;
    EMPTY(&m, el);
    uint64_t buf = mt_scratch();
    m.w[0] = 0x1511;
    m.w[1] = 24;
    m.w[2] = el;
    m.w[3] = MT_REPLY;
    m.w[5] = 716201;
    memcpy(mac_host(buf), m.w, 24);
    uint64_t a[8] = { buf, 0x200000003ull, 0x1511u | (uint64_t)24 << 32, el | (uint64_t)MT_REPLY << 32,
                      (uint64_t)716201u << 32, 0, sizeof m.w, 0 };
    EXPECT(mac_mach_msg2(NULL, a), 0u);
    memcpy(m.w, mac_host(buf), 64);
    return mt_simple(&m, 716201, 0x1200u);
}

TEST(eventlinks_are_made_associated_and_destroyed_as_on_the_mac)
{
    FRESH();
    uint32_t el[2] = { 0, 0 }, x[2];
    CHECK_EQ(el_create(MAC_NAME_TASK, 0, x), 4);
    CHECK_EQ(el_create(MAC_NAME_TASK, 2, x), 4);
    CHECK_EQ(el_create(MAC_NAME_HOST, 1, x), 4);
    CHECK_EQ(el_create(MAC_NAME_THREAD, 1, x), 4);
    msg m;
    EMPTY(&m, MAC_NAME_TASK);
    CHECK_EQ(rc(&m, 716200), MT_MIG_BAD_ARGUMENTS);
    CHECK_EQ(el_create(MAC_NAME_TASK, 1, el), 0);
    CHECK(el[0] != el[1]);
    for (int i = 0; i < 2; i++) {
        CHECK_EQ(mt_type(el[i]), 0x10000u);
        CHECK_EQ(mt_urefs(el[i]), 1u);
        REQ(&m, MAC_NAME_TASK, el[i]);
        CHECK_EQ(rc(&m, 3230), 0);
        CHECK_EQ(W(&m, 36), 43u);
    }
    CHECK_EQ(el_assoc(el[0], MAC_NAME_THREAD, 0, 0), 0);
    CHECK_EQ(el_assoc(el[0], MAC_NAME_THREAD, 0, 0), 13);
    CHECK_EQ(el_assoc(el[1], MAC_NAME_THREAD, 0, 1), 4);
    CHECK_EQ(el_disassoc(el[1], 0), 4);
    CHECK_EQ(el_assoc(el[1], 0, 0, 1), 0);
    CHECK_EQ(el_disassoc(el[1], 0), 0);
    CHECK_EQ(el_assoc(el[1], 0, 0, 0), 4);
    CHECK_EQ(el_assoc(el[1], MAC_NAME_THREAD, 0x1000, 0), 4);
    CHECK_EQ(el_assoc(el[1], MAC_NAME_TASK, 0, 0), 4);
    CHECK_EQ(el_disassoc(el[0], 0), 0);
    CHECK_EQ(el_disassoc(el[0], 0), 4);
    CHECK_EQ(el_disassoc(el[0], 1), 4);
    CHECK_EQ(el_assoc(MAC_NAME_TASK, MAC_NAME_THREAD, 0, 0), 37);
    CHECK_EQ(el_disassoc(MAC_NAME_TASK, 0), 37);
    CHECK_EQ(el_destroy(MAC_NAME_TASK), 0);
    CHECK_EQ(mt_type(MAC_NAME_TASK), 0x10000u);
    CHECK_EQ(el_destroy(el[0]), 0);
    CHECK_EQ(mt_type(el[0]), 0xffffffffu);
    CHECK_EQ(mt_type(el[1]), 0x10000u);
    REQ(&m, MAC_NAME_TASK, el[1]);
    CHECK_EQ(rc(&m, 3230), 0);
    CHECK_EQ(W(&m, 36), 43u);
    CHECK_EQ(el_assoc(el[1], MAC_NAME_THREAD, 0, 0), 37);
    CHECK_EQ(el_disassoc(el[1], 0), 37);
    CHECK_EQ(el_destroy(el[1]), 0);
    CHECK_EQ(mt_type(el[1]), 0xffffffffu);
    uint32_t e2[2];
    CHECK_EQ(el_create(MAC_NAME_TASK, 1, e2), 0);
    CHECK_EQ(mac_ipc_deallocate(e2[0]), 0);
    CHECK_EQ(el_assoc(e2[1], MAC_NAME_THREAD, 0, 0), 37);
}
