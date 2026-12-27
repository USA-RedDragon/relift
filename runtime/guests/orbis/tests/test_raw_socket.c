#include "orbis_int.h"
#include "runner.h"


static int raw_socket_call(rl_ctx *c, uint32_t nr, uint64_t a, uint64_t b, uint64_t d)
{
    c->r[RL_X64_RAX] = nr;
    c->r[RL_X64_RDI] = a;
    c->r[RL_X64_RSI] = b;
    c->r[RL_X64_RDX] = d;
    return rl_x64_trap(c, rl_orbis_mem(), RL_X64_TRAP_SYSCALL);
}

static void raw_socket_lifetime(bool ps5)
{
    rl_orbis_set_bits(36);
    CHECK_EQ(ps5 ? rl_orbis_init_ps5_space(NULL, false, 0) : rl_orbis_init(NULL), 0);
    rl_orbis_install_hooks();
    rl_ctx c = { 0 };
    c.cf = 1;
    CHECK_EQ(raw_socket_call(&c, 97, 2, 2, 0), RL_OK);
    CHECK_EQ(c.cf, 0);
    uint64_t fd = c.r[RL_X64_RAX];
    CHECK_EQ(fd, 3);
    CHECK_EQ(raw_socket_call(&c, 6, fd, 0, 0), RL_OK);
    CHECK_EQ(c.cf, 0);
    CHECK_EQ(c.r[RL_X64_RAX], 0);
    CHECK_EQ(raw_socket_call(&c, 6, fd, 0, 0), RL_OK);
    CHECK_EQ(c.cf, 1);
    CHECK_EQ(c.r[RL_X64_RAX], 9);
    CHECK_EQ(raw_socket_call(&c, 97, 2, 2, 17), RL_OK);
    CHECK_EQ(c.cf, 0);
    CHECK_EQ(c.r[RL_X64_RAX], fd);
    CHECK_EQ(raw_socket_call(&c, 6, fd, 0, 0), RL_OK);
    CHECK_EQ(c.cf, 0);

}

TEST(orbis_raw_socket_lifetime_ps4) { raw_socket_lifetime(false); }
TEST(orbis_raw_socket_lifetime_ps5) { raw_socket_lifetime(true); }
