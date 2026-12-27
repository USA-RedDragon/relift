#include "orbis_int.h"
#include "runner.h"

static const uint64_t addr = UINT64_C(0x404000);
static const uint64_t len_addr = UINT64_C(0x404020);

static int socket_name_call(rl_ctx *c, uint32_t nr, uint64_t a, uint64_t b, uint64_t d)
{
    c->r[RL_X64_RAX] = nr;
    c->r[RL_X64_RDI] = a;
    c->r[RL_X64_RSI] = b;
    c->r[RL_X64_RDX] = d;
    return rl_x64_trap(c, rl_orbis_mem(), RL_X64_TRAP_SYSCALL);
}

static void raw_socket_name(bool ps5, bool bind_socket)
{
    rl_orbis_set_bits(36);
    CHECK_EQ(ps5 ? rl_orbis_init_ps5_space(NULL, false, 0) : rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(addr, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    rl_orbis_install_hooks();
    rl_ctx c = { 0 };
    CHECK_EQ(socket_name_call(&c, 97, 2, 2, 0), RL_OK);
    CHECK_EQ(c.cf, 0);
    uint64_t fd = c.r[RL_X64_RAX];
    if (bind_socket) {
        const uint8_t input[16] = { 0, 2, 0, 0, 127, 0, 0, 1 };
        CHECK(rl_orbis_write(addr, input, sizeof input));
        CHECK_EQ(socket_name_call(&c, 104, 0, addr, sizeof input), RL_OK);
        CHECK_EQ(c.cf, 1);
        CHECK_EQ(c.r[RL_X64_RAX], 38);
        CHECK_EQ(socket_name_call(&c, 104, fd, 0, sizeof input), RL_OK);
        CHECK_EQ(c.cf, 1);
        CHECK_EQ(c.r[RL_X64_RAX], 14);
        CHECK_EQ(socket_name_call(&c, 104, fd, addr, sizeof input), RL_OK);
        CHECK_EQ(c.cf, 0);
        CHECK_EQ(c.r[RL_X64_RAX], 0);
    }
    uint8_t bytes[20];
    memset(bytes, 0xa5, sizeof bytes);
    CHECK(rl_orbis_write(addr, bytes, sizeof bytes));
    uint32_t len = sizeof bytes;
    CHECK(rl_orbis_write(len_addr, &len, sizeof len));
    CHECK_EQ(socket_name_call(&c, 32, fd, addr, len_addr), RL_OK);
    CHECK_EQ(c.cf, 0);
    CHECK(rl_orbis_read(len_addr, &len, sizeof len));
    CHECK_EQ(len, 16);
    CHECK(rl_orbis_read(addr, bytes, sizeof bytes));
    CHECK_EQ(bytes[0], 16);
    CHECK_EQ(bytes[1], 2);
    CHECK_EQ(bytes[2] != 0 || bytes[3] != 0, bind_socket);
    CHECK_EQ(bytes[4], bind_socket ? 127 : 0);
    CHECK_EQ(bytes[5], 0);
    CHECK_EQ(bytes[6], 0);
    CHECK_EQ(bytes[7], bind_socket ? 1 : 0);
    for (size_t i = 8; i < 16; ++i)
        CHECK_EQ(bytes[i], 0);
    for (size_t i = 16; i < sizeof bytes; ++i)
        CHECK_EQ(bytes[i], 0xa5);
    uint8_t guard[3] = { 0xa5, 0xa5, 0xa5 };
    len = 2;
    CHECK(rl_orbis_write(addr, guard, sizeof guard));
    CHECK(rl_orbis_write(len_addr, &len, sizeof len));
    CHECK_EQ(socket_name_call(&c, 32, fd, addr, len_addr), RL_OK);
    CHECK_EQ(c.cf, 0);
    CHECK(rl_orbis_read(addr, guard, sizeof guard));
    CHECK_EQ(guard[0], 16);
    CHECK_EQ(guard[1], 2);
    CHECK_EQ(guard[2], 0xa5);
    CHECK(rl_orbis_read(len_addr, &len, sizeof len));
    CHECK_EQ(len, 2);
    CHECK_EQ(socket_name_call(&c, 6, fd, 0, 0), RL_OK);
    CHECK_EQ(c.cf, 0);
    CHECK_EQ(socket_name_call(&c, 32, fd, addr, len_addr), RL_OK);
    CHECK_EQ(c.cf, 1);
    CHECK_EQ(c.r[RL_X64_RAX], 9);
}

TEST(orbis_raw_socket_name_unbound_ps4) { raw_socket_name(false, false); }
TEST(orbis_raw_socket_name_unbound_ps5) { raw_socket_name(true, false); }
TEST(orbis_raw_socket_name_bound_ps4) { raw_socket_name(false, true); }
TEST(orbis_raw_socket_name_bound_ps5) { raw_socket_name(true, true); }
