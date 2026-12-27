#include "orbis_int.h"
#include "runner.h"

static const uint32_t loopback = UINT32_C(0x7f000001);
static const uint8_t payload = 0x5a;

static int64_t bind_receiver(rl_net_sock *s, void *arg)
{
    uint32_t ip = 0;
    uint16_t port = 0;
    if (rl_net_local(s, &ip, &port) && (ip != 0 || port != 0))
        return 1;
    if (!rl_net_bind(s, loopback, 0) || !rl_net_local(s, &ip, &port) || ip != loopback || !port)
        return 2;
    *(uint16_t *)arg = port;
    return 0;
}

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

static int loopback_call(rl_ctx *c, uint32_t nr, uint64_t a, uint64_t b)
{
    c->r[RL_X64_RAX] = nr;
    c->r[RL_X64_RDI] = a;
    c->r[RL_X64_RSI] = b;
    c->r[RL_X64_RDX] = 0;
    return rl_x64_trap(c, rl_orbis_mem(), RL_X64_TRAP_SYSCALL);
}

static void raw_socket_loopback(bool ps5)
{
    rl_orbis_set_bits(36);
    CHECK_EQ(ps5 ? rl_orbis_init_ps5_space(NULL, false, 0) : rl_orbis_init(NULL), 0);
    rl_orbis_install_hooks();
    rl_ctx c = { 0 };
    CHECK_EQ(loopback_call(&c, 97, 2, 2), RL_OK);
    CHECK_EQ(c.cf, 0);
    int fd = (int)c.r[RL_X64_RAX];
    uint16_t port = 0;
    CHECK_EQ(rl_orbis_fd_visit_socket(0, bind_receiver, &port), -RL_ORBIS_ENOTSOCK);
    CHECK_EQ(rl_orbis_fd_visit_socket(fd, bind_receiver, &port), 0);
    CHECK_EQ(loopback_call(&c, 41, (uint64_t)fd, 0), RL_OK);
    CHECK_EQ(c.cf, 0);
    int alias = (int)c.r[RL_X64_RAX];
    CHECK(alias != fd);
    CHECK_EQ(loopback_call(&c, 6, (uint64_t)fd, 0), RL_OK);
    CHECK_EQ(c.cf, 0);
    CHECK_EQ(rl_orbis_fd_visit_socket(fd, bind_receiver, &port), -RL_ORBIS_EBADF);
    rl_net_sock *peer = rl_net_udp(loopback, 0);
    CHECK(peer != NULL);
    uint16_t peer_port = 0;
    CHECK(rl_net_local(peer, NULL, &peer_port));
    CHECK_EQ(rl_net_sendto(peer, &payload, sizeof payload, loopback, port), 1);
    CHECK_EQ(rl_orbis_fd_visit_socket(alias, read_receiver, &peer_port), 0);
    CHECK_EQ(loopback_call(&c, 6, (uint64_t)alias, 0), RL_OK);
    CHECK_EQ(c.cf, 0);
    int error = 0;
    rl_net_sock *replacement = rl_net_udp_open(&error);
    CHECK(replacement != NULL);
    CHECK(rl_net_bind(replacement, loopback, port));
    rl_net_close(replacement);
    rl_net_close(peer);
}

TEST(orbis_raw_socket_loopback_ps4) { raw_socket_loopback(false); }
TEST(orbis_raw_socket_loopback_ps5) { raw_socket_loopback(true); }
