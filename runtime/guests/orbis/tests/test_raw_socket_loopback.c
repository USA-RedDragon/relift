#include "orbis_int.h"
#include "runner.h"

static const uint32_t loopback = UINT32_C(0x7f000001);
static const uint8_t payload = 0x5a;

static int64_t read_receiver(rl_net_sock *s, void *arg)
{
    rl_net_sock *sockets[] = { s };
    const uint8_t events[] = { RL_NET_IN };
    uint8_t got_events[] = { 0 };
    uint32_t ip = 0;
    uint16_t port = 0;
    uint8_t byte = 0;
    if (rl_net_poll(sockets, events, got_events, 1, 500) != 1 || got_events[0] != RL_NET_IN)
        return 1;
    if (rl_net_recvfrom(s, &byte, sizeof byte, &ip, &port) != 1)
        return 2;
    return byte != payload || ip != loopback || port != *(uint16_t *)arg ? 3 : 0;
}

static int loopback_call(rl_ctx *c, uint32_t nr, uint64_t a, uint64_t b, uint64_t d)
{
    c->r[RL_X64_RAX] = nr;
    c->r[RL_X64_RDI] = a;
    c->r[RL_X64_RSI] = b;
    c->r[RL_X64_RDX] = d;
    return rl_x64_trap(c, rl_orbis_mem(), RL_X64_TRAP_SYSCALL);
}

static void raw_socket_loopback(bool ps5)
{
    rl_orbis_set_bits(36);
    CHECK_EQ(ps5 ? rl_orbis_init_ps5_space(NULL, false, 0) : rl_orbis_init(NULL), 0);
    const uint64_t addr = UINT64_C(0x404000), len_addr = addr + 32;
    CHECK_EQ(rl_orbis_map_fixed(addr, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    rl_orbis_install_hooks();
    rl_ctx c = { 0 };
    CHECK_EQ(loopback_call(&c, 97, 2, 2, 0), RL_OK);
    CHECK_EQ(c.cf, 0);
    int fd = (int)c.r[RL_X64_RAX];
    uint8_t guest[16] = { 16, 2, 0, 0, 127, 0, 0, 1 };
    uint32_t len = sizeof guest;
    CHECK(rl_orbis_write(addr, guest, sizeof guest));
    CHECK(rl_orbis_write(len_addr, &len, sizeof len));
    CHECK_EQ(loopback_call(&c, 104, (uint64_t)fd, addr, sizeof guest), RL_OK);
    CHECK_EQ(c.cf, 0);
    CHECK_EQ(loopback_call(&c, 32, (uint64_t)fd, addr, len_addr), RL_OK);
    CHECK_EQ(c.cf, 0);
    CHECK(rl_orbis_read(addr, guest, sizeof guest));
    const uint16_t port = (uint16_t)((unsigned)guest[2] << 8 | guest[3]);
    CHECK(port != 0);
    CHECK_EQ(loopback_call(&c, 41, (uint64_t)fd, 0, 0), RL_OK);
    CHECK_EQ(c.cf, 0);
    int alias = (int)c.r[RL_X64_RAX];
    CHECK(alias != fd);
    CHECK_EQ(loopback_call(&c, 6, (uint64_t)fd, 0, 0), RL_OK);
    CHECK_EQ(c.cf, 0);
    rl_net_sock *peer = rl_net_udp(loopback, 0);
    CHECK(peer != NULL);
    uint16_t peer_port = 0;
    CHECK(rl_net_local(peer, NULL, &peer_port));
    CHECK_EQ(rl_net_sendto(peer, &payload, sizeof payload, loopback, port), 1);
    CHECK_EQ(rl_orbis_fd_visit_socket(alias, read_receiver, &peer_port), 0);
    CHECK_EQ(loopback_call(&c, 6, (uint64_t)alias, 0, 0), RL_OK);
    CHECK_EQ(c.cf, 0);
    int error = 0;
    rl_net_sock *replacement = rl_net_udp_open(&error);
    CHECK(replacement != NULL);
    CHECK(rl_net_bind(replacement, loopback, port, NULL));
    rl_net_close(replacement);
    rl_net_close(peer);
}

TEST(orbis_raw_socket_loopback_ps4) { raw_socket_loopback(false); }
TEST(orbis_raw_socket_loopback_ps5) { raw_socket_loopback(true); }
