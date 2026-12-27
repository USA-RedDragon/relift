#include "arm64.h"
#include "compat.h"
#include "hostio.h"
#include "linux_priv.h"
#include "runner.h"
#include "sys_proc.h"

#include <string.h>

static const rl_linux_segment pv_segments[] = {
    { 0x400000, L_PAGE, 0, L_PAGE, RL_LINUX_RX },
    { 0x401000, 2 * L_PAGE, L_PAGE, L_PAGE, RL_LINUX_RW },
};
static uint8_t pv_image[2 * L_PAGE];
static const uint8_t pv_image_id[32] = { 0 };
static const rl_linux_module pv_modules[] = {
    {
        .name = "prog",
        .role = RL_LINUX_MAIN,
        .file = pv_image,
        .file_size = sizeof pv_image,
        .segments = pv_segments,
        .segment_count = 2,
        .base = 0x400000,
        .span = 3 * L_PAGE,
        .entry = 0x400000,
        .phdr = 0x400040,
        .phent = 56,
        .phnum = 3,
    },
};
static rl_linux_program pv_prog = {
    .name = "prog",
    .exec_path = "/bin/prog",
    .modules = pv_modules,
    .module_count = 1,
    .code_lo = 0x400000,
    .code_hi = 0x403000,
    .stack_size = 0x800000,
    .image_id = pv_image_id,
};
static char *pv_args[] = { "prog" };

static rl_ctx *pv_boot(void)
{
    memset(pv_image, 0, sizeof pv_image);
    rl_ctx *c = NULL;
    return lx_start(&pv_prog, 1, pv_args, &c) == 0 ? c : NULL;
}

static int64_t pv_sys(rl_ctx *c, uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    c->x[0] = a0;
    c->x[1] = a1;
    c->x[2] = a2;
    c->x[3] = a3;
    c->x[4] = c->x[5] = 0;
    c->x[8] = nr;
    int rc = rl_svc(c, rl_mem_base(), 0);
    return rc == RL_PENDING ? INT64_MIN : (int64_t)c->x[0];
}

enum { PM = 0x401000, UTS = PM + 0x100, NAME = PM + 0x400 };

static void seed(bool root)
{
    uint32_t id = root ? 0 : 1000;
    lx_cred_seed((const uint32_t[3]){ id, id, id }, (const uint32_t[3]){ id, id, id }, (const uint32_t[1]){ id }, 1, root);
}
enum {
    PK_NR_ADD = 217, PK_NR_REQUEST = 218, PK_NR_CTL = 219,
    PK_ENOKEY = 126,
    PK_PROCESS = -2,
    PK_UPDATE = 2, PK_UNLINK = 9, PK_SEARCH = 10, PK_READ = 11, PK_SETPERM = 5,
    PK_USR_SETATTR = 0x00200000, PK_USR_READ = 0x00020000,
    PK_TYPE = PM + 0x500, PK_DESC = PM + 0x540, PK_PAYLOAD = PM + 0x600,
    PK_OUT = PM + 0x640, PK_RING_TYPE = PM + 0x680, PK_RING_DESC = PM + 0x6c0,
};

static const uint8_t pk_initial[] = { 0x4b, 0x00, 0x81, 0xff };
static const uint8_t pk_replacement[] = { 0x51, 0x00, 0x62 };
static const uint8_t pk_updated[] = { 0xab, 0x00, 0xcd, 0x35, 0x19 };

static int64_t pk_sys(rl_ctx *c, uint32_t nr, uint64_t a0, uint64_t a1,
                      uint64_t a2, uint64_t a3, uint64_t a4)
{
    c->x[0] = a0;
    c->x[1] = a1;
    c->x[2] = a2;
    c->x[3] = a3;
    c->x[4] = a4;
    c->x[5] = 0;
    c->x[8] = nr;
    int rc = rl_svc(c, rl_mem_base(), 0);
    return rc == RL_PENDING ? INT64_MIN : (int64_t)c->x[0];
}

static void pk_seed(const char *description)
{
    seed(false);
    memcpy(rl_mem_base() + PK_TYPE, "user", sizeof "user");
    memcpy(rl_mem_base() + PK_DESC, description, strlen(description) + 1);
    memcpy(rl_mem_base() + PK_PAYLOAD, pk_initial, sizeof pk_initial);
}

static int64_t pk_add(rl_ctx *c, size_t size, int32_t ring)
{
    return pk_sys(c, PK_NR_ADD, PK_TYPE, PK_DESC, PK_PAYLOAD, size, (uint32_t)ring);
}

static int64_t pk_request(rl_ctx *c)
{
    return pv_sys(c, PK_NR_REQUEST, PK_TYPE, PK_DESC, 0, 0);
}

static int64_t pk_search(rl_ctx *c, int32_t src, int32_t dst)
{
    return pk_sys(c, PK_NR_CTL, PK_SEARCH, (uint32_t)src, PK_TYPE, PK_DESC, (uint32_t)dst);
}

static int64_t pk_ring(rl_ctx *c, const char *description)
{
    memcpy(rl_mem_base() + PK_RING_TYPE, "keyring", sizeof "keyring");
    memcpy(rl_mem_base() + PK_RING_DESC, description, strlen(description) + 1);
    return pk_sys(c, PK_NR_ADD, PK_RING_TYPE, PK_RING_DESC, 0, 0, (uint32_t)PK_PROCESS);
}

TEST(linux_keyrings_add_copies_payload_and_updates_a_matching_user_key)
{
    rl_ctx *c = pv_boot();
    CHECK(c != NULL);
    pk_seed("relift.test.add");
    CHECK_EQ(pk_request(c), -PK_ENOKEY);
    int64_t key = pk_add(c, sizeof pk_initial, PK_PROCESS);
    CHECK(key > 0 && key <= INT32_MAX);
    CHECK_EQ(pk_request(c), key);

    uint8_t *out = rl_mem_base() + PK_OUT;
    memset(rl_mem_base() + PK_PAYLOAD, 0x3c, sizeof pk_initial);
    memset(out, 0x5a, 16);
    CHECK_EQ(pv_sys(c, PK_NR_CTL, PK_READ, key, 0, 0), sizeof pk_initial);
    CHECK_EQ(pv_sys(c, PK_NR_CTL, PK_READ, key, PK_OUT, 2), sizeof pk_initial);
    CHECK_EQ(out[2], 0x5a);
    CHECK_EQ(pv_sys(c, PK_NR_CTL, PK_READ, key, PK_OUT, 16), sizeof pk_initial);
    CHECK(memcmp(out, pk_initial, sizeof pk_initial) == 0);
    CHECK_EQ(out[sizeof pk_initial], 0x5a);

    memcpy(rl_mem_base() + PK_PAYLOAD, pk_replacement, sizeof pk_replacement);
    CHECK_EQ(pk_add(c, sizeof pk_replacement, PK_PROCESS), key);
    CHECK_EQ(pv_sys(c, PK_NR_CTL, PK_READ, key, PK_OUT, 16), sizeof pk_replacement);
    CHECK(memcmp(out, pk_replacement, sizeof pk_replacement) == 0);

    memcpy(rl_mem_base() + PK_PAYLOAD, pk_updated, sizeof pk_updated);
    CHECK_EQ(pv_sys(c, PK_NR_CTL, PK_UPDATE, key, PK_PAYLOAD, sizeof pk_updated), 0);
    CHECK_EQ(pv_sys(c, PK_NR_CTL, PK_READ, key, PK_OUT, 16), sizeof pk_updated);
    CHECK(memcmp(out, pk_updated, sizeof pk_updated) == 0);
}

TEST(linux_keyrings_enforce_destination_and_payload_permissions)
{
    rl_ctx *c = pv_boot();
    CHECK(c != NULL);
    pk_seed("relift.test.perm");
    int64_t key = pk_add(c, sizeof pk_initial, PK_PROCESS);
    CHECK(key > 0 && key <= INT32_MAX);
    CHECK_EQ(pk_search(c, PK_PROCESS, 0), key);

    CHECK_EQ(pv_sys(c, PK_NR_CTL, PK_SETPERM, key, PK_USR_SETATTR, 0), 0);
    memset(rl_mem_base() + PK_OUT, 0x5a, 16);
    CHECK_EQ(pv_sys(c, PK_NR_CTL, PK_READ, key, PK_OUT, 16), -L_EACCES);
    CHECK_EQ(rl_mem_base()[PK_OUT], 0x5a);
    CHECK_EQ(pv_sys(c, PK_NR_CTL, PK_UPDATE, key, PK_PAYLOAD, 1), -L_EACCES);
    CHECK_EQ(pk_request(c), -PK_ENOKEY);
    CHECK_EQ(pv_sys(c, PK_NR_CTL, PK_SETPERM, key, PK_USR_SETATTR | PK_USR_READ, 0), 0);
    CHECK_EQ(pv_sys(c, PK_NR_CTL, PK_READ, key, PK_OUT, 16), sizeof pk_initial);
    CHECK(memcmp(rl_mem_base() + PK_OUT, pk_initial, sizeof pk_initial) == 0);
    CHECK_EQ(pk_request(c), -PK_ENOKEY);

    int64_t ring = pk_ring(c, "relift.test.no-write-or-search");
    CHECK(ring > 0 && ring <= INT32_MAX);
    CHECK_EQ(pv_sys(c, PK_NR_CTL, PK_SETPERM, ring, PK_USR_SETATTR, 0), 0);
    CHECK_EQ(pk_add(c, sizeof pk_initial, (int32_t)ring), -L_EACCES);
    CHECK_EQ(pk_search(c, (int32_t)ring, 0), -L_EACCES);
}

TEST(linux_keyrings_logon_payload_is_never_copied_to_the_guest)
{
    rl_ctx *c = pv_boot();
    CHECK(c != NULL);
    pk_seed("invalid");
    memcpy(rl_mem_base() + PK_TYPE, "logon", sizeof "logon");
    CHECK_EQ(pk_add(c, sizeof pk_initial, PK_PROCESS), -L_EINVAL);
    memcpy(rl_mem_base() + PK_DESC, "service:valid", sizeof "service:valid");
    int64_t key = pk_add(c, sizeof pk_initial, PK_PROCESS);
    CHECK(key > 0 && key <= INT32_MAX);
    CHECK_EQ(pk_request(c), key);
    memset(rl_mem_base() + PK_OUT, 0x5a, 8);
    CHECK_EQ(pv_sys(c, PK_NR_CTL, PK_READ, key, PK_OUT, 8), -L_ENOTSUP);
    CHECK_EQ(rl_mem_base()[PK_OUT], 0x5a);
}

TEST(linux_keyrings_unlink_one_route_without_dropping_another)
{
    rl_ctx *c = pv_boot();
    CHECK(c != NULL);
    pk_seed("relift.test.unlink");
    int64_t key = pk_add(c, sizeof pk_initial, PK_PROCESS);
    CHECK(key > 0 && key <= INT32_MAX);
    int64_t ring = pk_ring(c, "relift.test.second-route");
    CHECK(ring > 0 && ring <= INT32_MAX && ring != key);

    CHECK_EQ(pk_search(c, PK_PROCESS, (int32_t)ring), key);
    CHECK_EQ(pk_search(c, (int32_t)ring, 0), key);
    CHECK_EQ(pv_sys(c, PK_NR_CTL, PK_UNLINK, key, (uint32_t)PK_PROCESS, 0), 0);
    CHECK_EQ(pv_sys(c, PK_NR_CTL, PK_UNLINK, key, (uint32_t)PK_PROCESS, 0), -L_ENOENT);
    CHECK_EQ(pk_search(c, (int32_t)ring, 0), key);
    CHECK_EQ(pk_request(c), key);
    CHECK_EQ(pv_sys(c, PK_NR_CTL, PK_UNLINK, key, ring, 0), 0);
    CHECK_EQ(pk_search(c, (int32_t)ring, 0), -PK_ENOKEY);
    CHECK_EQ(pk_request(c), -PK_ENOKEY);
}
