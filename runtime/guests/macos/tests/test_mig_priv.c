/**
 * @file test_mig_priv.c
 * @brief The host_priv (400 to 425), host_security (600, 601), task_access (27000 to 27002) and mach_eventlink
 * (716200 to 716203) routines and mach_host's kernel lists (218, 220, 227, 235), against what the Mac answers an
 * ordinary arm64 process (oracle priv1.c, misc2.c, kext1.c, kext2.c, kext4.c, eventlink1.c and eventlink2.c on
 * Mac14,3, macOS 26.4.1).
 */
#include "mig_test.h"
#include "mig_zones.h"
#include "data_sha256.h"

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

/** @brief kext_request with the nul-terminated request s at log flags 1: OSKext's result, the response's size and
 * SHA-256 as hex (empty for none) and the log's size. */
static int32_t kext_answer(const char *s, uint32_t *size, char hex[65], uint32_t *logsize)
{
    uint32_t n = (uint32_t)strlen(s) + 1;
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
    m.w[13] = 1;
    m.w[14] = n;
    m.len = 60;
    hex[0] = 0;
    *size = 0;
    if (call(&m, 425) || !(W(&m, 0) & 0x80000000u))
        return (int32_t)W(&m, 32);
    mt_complex(&m, 425, 80, 2);
    *size = W(&m, 40);
    EXPECT(W(&m, 68), *size);
    *logsize = W(&m, 56);
    if (*size) {
        rl_data_sha256_state st;
        uint8_t d[32];
        rl_data_sha256_init(&st);
        rl_data_sha256_add(&st, mac_host(W64(&m, 28)), *size);
        rl_data_sha256_final(&st, d);
        for (int i = 0; i < 32; i++)
            snprintf(hex + 2 * i, 3, "%02x", d[i]);
    }
    return (int32_t)W(&m, 76);
}

#define KPRED(p) "<key>Kext Request Predicate</key><string>" p "</string>"
#define KARGS(a) "<key>Kext Request Arguments</key><dict>" a "</dict>"
#define KIDS(x) "<key>CFBundleIdentifier</key>" x
#define KKEYS(x) "<key>Kext Request Info Keys</key>" x
#define KS(x) "<string>" x "</string>"
#define KGL KPRED("Get Loaded Kext Info")
#define KALL                                                                                                           \
    KS("OSBundleMachOHeaders") KS("OSBundleCPUType") KS("OSBundleCPUSubtype") KS("CFBundleIdentifier")              \
    KS("CFBundlePackageType") KS("CFBundleVersion") KS("OSBundleCompatibleVersion") KS("OSBundlePath")               \
    KS("OSBundleExecutablePath") KS("OSBundleUUID") KS("OSBundleTextUUID") KS("_InfoPlistDigest")                   \
    KS("_BundleCollectionType") KS("_AuxKCAvailability") KS("OSBundleAllowUserLoad") KS("OSBundleLibraries")        \
    KS("OSKernelResource") KS("OSBundleIsInterface") KS("OSBundlePrelinked") KS("OSBundleStarted")                  \
    KS("OSBundleLoadTag") KS("OSBundleLoadAddress") KS("OSBundleCacheLoadAddress") KS("OSBundleKextsInKernelText")  \
    KS("OSBundleExecLoadAddress") KS("OSBundleLoadSize") KS("OSBundleExecLoadSize") KS("OSBundleWiredSize")          \
    KS("OSBundleDependencies") KS("OSBundleClasses") KS("OSBundleRetainCount")

TEST(kext_request_answers_the_macs_kext_list_with_oskexts_filters)
{
    FRESH();
    static const struct {
        const char *req;
        int32_t op;
        uint32_t size;
        const char *sha;
        uint32_t log;
    } want[] = {
        { "<dict>" KGL KARGS(KKEYS("<array>" KS("OSBundleTextUUID") "</array>")) "</dict>", 0, 70657,
          "8499ce3f5168adb6191ef4939098d53dff8f979b59284e32a10e4d1a7d2a8e4f", 67 },
        { "<dict>" KGL KARGS(KIDS("<array>" KS("com.apple.kpi.bsd") "</array>")
                                 KKEYS("<array>" KS("OSBundleTextUUID") "</array>")) "</dict>",
          0, 268, "cd2c1184149a0269b77fb8e6b05c2fa0f5f2c0252f2572bc771c5ddffcf7b772", 67 },
        { "<dict>" KGL KARGS(KIDS("<array>" KS("com.apple.kpi.bsd") KS("__kernel__") "</array>")
                                 KKEYS("<array>" KS("OSBundleUUID") KS("OSBundleTextUUID") "</array>")) "</dict>",
          0, 511, "8b76c7c8b36d490794bd5a8aabb7241fbe73636bb7581a6bc34143173e05e088", 67 },
        { "<dict>" KGL KARGS(KIDS(KS("com.apple.kpi.bsd")) KKEYS("<array>" KS("CFBundleVersion") "</array>")) "</dict>",
          0, 66571, "9d27ad0605fa10e83d55af32d5127712fcaa84f07a42d1fc5c54ba2a6bae9dd7", 67 },
        { "<dict>" KGL KARGS(KIDS("<array></array>") KKEYS("<array>" KS("CFBundleVersion") "</array>")) "</dict>", 0,
          66571, "9d27ad0605fa10e83d55af32d5127712fcaa84f07a42d1fc5c54ba2a6bae9dd7", 67 },
        { "<dict>" KGL KARGS(KIDS("<array>" KS("no.such.kext") "</array>")) "</dict>", 0, 21,
          "3a713a8a738d2771e1a69cd23dffced9f7890446f2bb3c50e90618d6bbff9ba3", 67 },
        { "<dict>" KGL KARGS(KIDS("<array>" KS("com.apple.kpi.bsd") "</array>") KKEYS("<array></array>")) "</dict>", 0,
          1399, "37d4e831c405ebb64772a56e62585d38b10cac1727ff7d167fc3da22c1df56fd", 67 },
        { "<dict>" KGL KARGS(KKEYS(KS("CFBundleVersion"))) "</dict>", (int32_t)0xdc008005, 0, "", 170 },
        { "<dict>" KGL KARGS(KKEYS("<array><integer>1</integer></array>")) "</dict>", (int32_t)0xdc008005, 0, "",
          170 },
        { "<dict>" KGL KARGS(KKEYS("<array>" KS("Nope") "</array>")) "</dict>", 0, 52721,
          "ebc749f847233993aea4c2a4cd826f1129381c0d5bac0ea9afcde8bfdb5ab686", 67 },
        { "<dict>" KGL KARGS(KKEYS("<array>" KS("OSBundleAllPrelinked") "</array>")) "</dict>", 0, 88441,
          "01ad4d4d369d4d2b768036bde107842b9c5f3595a1f33a25bcd40b920bc78bc5", 67 },
        { "<dict>" KGL KARGS(KKEYS("<array>" KS("OSBundleAllPrelinked") KALL "</array>")) "</dict>", 0, 1809112,
          "995feb92c31aaefb31649adf19a70823c1588f90187adfef04487ae9bf0616f2", 67 },
        { "<dict>" KPRED("Get Loaded Kext Info By UUID") KARGS(KKEYS("<array>" KS("CFBundleVersion") "</array>"))
          "</dict>", 0, 67085, "e2ad321b16f240fbd36e80400e7f0c5affa4d51940043f1836643d78c793f2e7", 67 },
        { "<dict>" KPRED("Get Loaded Kext Info By UUID") "</dict>", 0, 1452974,
          "386a5ac4e84b3729fc1195383903af933836722b5a88dbaf22a2c3822c222961", 67 },
        { "<dict>" KPRED("Get Loaded Kext Info By UUID") KARGS(KIDS("<array>" KS("26B2EF3A-FD7A-3808-974A-3E144F34D34C")
                                                                      "</array>")
                                                                 KKEYS("<array>" KS("CFBundleVersion") "</array>"))
          "</dict>", 0, 207, "e0fc63517a9e7ea5b9383037d3ee5fc54db55febc20d3dcd66cca51af611ec56", 67 },
        { "<dict>" KGL "</dict>", 0, 1494946, "d6035e3738af87ea718c92aca2c7af6650dbf64dc79d8caaa166d67e529b6974", 67 },
        { "<dict>" KGL KARGS("<key>Delay Autounload</key><true/>" KIDS("<array>" KS("com.apple.kpi.bsd") "</array>")
                                 KKEYS("<array>" KS("CFBundleVersion") "</array>")) "</dict>",
          0, 253, "edd71023987f925d617aae3740d5bee9d7011196f5986b849cf256864764c20c", 67 },
        { "<dict>" KPRED("Get All Load Requests") "</dict>", 0, 11523,
          "00682c530704c39316e78629f434c9b6c50a3f640b43b68c4427b82c12b17c3a", 67 },
        { "<dict>" KPRED("Get Kext UUID by Address") KARGS("<key>Kext Request Lookup Address</key><integer size=\"64\">"
                                                           "0xfffffe0007004000</integer>") "</dict>",
          (int32_t)0xdc008005, 0, "", 67 },
        { "<dict>" KPRED("Get Kexts in Collection") "</dict>", (int32_t)0xdc008001, 0, "", 198 },
        { "<dict>" KPRED("Get Kexts in Collection") KARGS("<key>Collection Type</key>" KS("Primary")) "</dict>", 0,
          1729921, "79b98c14ec1389fef9e251f64b0679e599bfdc74408a39991c5ce99a280c09d5", 67 },
        { "<dict>" KPRED("Get Kexts in Collection") KARGS("<key>Collection Type</key>" KS("Any")
                                                              "<key>Loaded State</key>" KS("Loaded")
                                                                  KKEYS("<array>" KS("CFBundleVersion") "</array>"))
          "</dict>", 0, 66571, "9d27ad0605fa10e83d55af32d5127712fcaa84f07a42d1fc5c54ba2a6bae9dd7", 67 },
        { "<dict>" KPRED("Get Kexts in Collection") KARGS("<key>Collection Type</key>" KS("Codeless")
                                                              KKEYS("<array>" KS("CFBundleVersion") "</array>"))
          "</dict>", 0, 8481, "c530a31c16c4bb7d11f8310c88d3a208590e21ac984fbed888b9974450b789a2", 67 },
        { "<dict>" KPRED("Get Dexts") "</dict>", 0, 33658,
          "572c377670f3c6950af726e3937ea4d2c5a8ebc1f63859ea2c272f2a66680174", 67 },
        { "<dict>" KPRED("Get Dexts") KARGS(KKEYS("<array>" KS("OSBundleDextStateActiveUnloaded") KS("CFBundleVersion")
                                                  "</array>")) "</dict>",
          0, 7205, "ca1caaac904535c86429f8cf32ed6e6f6d5fd2632bdf87e2ecd8cfd94cd0e8d4", 67 },
        { "<dict>" KPRED("Get Dexts") KARGS(KIDS("<array>" KS("com.apple.AppleUserHIDDrivers") "</array>")
                                                KKEYS("<array>" KS("CFBundleVersion") "</array>")) "</dict>",
          0, 419, "f59cd2427c7a69eb4de19c43dcea3eb2ab0c35bdc72f978eeac426f1053a641b", 67 },
        { "<dict>" KPRED("Get Kernel Requests") "</dict>", (int32_t)0xdc008004, 0, "", 166 },
        { "<dict>" KPRED("Start") "</dict>", (int32_t)0xdc008004, 0, "", 166 },
        { "<dict>" KPRED("Unload") KARGS(KIDS(KS("com.apple.kpi.bsd"))) "</dict>", (int32_t)0xdc008004, 0, "", 166 },
    };
    for (unsigned i = 0; i < sizeof want / sizeof *want; i++) {
        uint32_t size = 0, log = 0;
        char hex[65];
        CHECK_EQ(kext_answer(want[i].req, &size, hex, &log), want[i].op);
        CHECK_EQ(size, want[i].size);
        CHECK_EQ(strcmp(hex, want[i].sha), 0);
        CHECK_EQ(log, want[i].log);
    }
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
