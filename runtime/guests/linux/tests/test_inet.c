#include "hostio.h"
#include "runner.h"

#include <string.h>

static void inet_loop(int family, int type)
{
    uint8_t addr[28] = { 2, 0, 0, 0, 127, 0, 0, 1 }, out[28] = { 0 };
    uint32_t len = family == 2 ? 16 : 28, n = len;
    if (family == 10) {
        addr[0] = 10;
        addr[4] = addr[7] = 0;
        addr[23] = 1;
    }
    int s = (int)hio_socket(family, type | L_O_NONBLOCK, 0);
    CHECK(s >= 0);
    CHECK(hio_get_status_flags(s) & L_O_NONBLOCK);
    CHECK(hio_bind(s, addr, len) == 0);
    CHECK(hio_sockname(s, false, addr, &n) == 0 && n == len && (addr[2] || addr[3]));
    int c = (int)hio_socket(family, type | L_O_NONBLOCK, 0);
    CHECK(c >= 0);
    int a = s;
    if (type == 1) {
        CHECK(!hio_listen(s, 2));
        CHECK(hio_accept(s, out, &n, false) == -L_EAGAIN);
        int rc = (int)hio_connect(c, addr, len);
        CHECK(!rc || rc == -L_EINPROGRESS);
        CHECK(hio_poll(c, L_POLLOUT, 2000000000) & L_POLLOUT);
        CHECK(hio_poll(s, L_POLLIN, 2000000000) & L_POLLIN);
        a = (int)hio_accept(s, out, &n, true);
        CHECK(a >= 0 && n == len && out[0] == family);
        CHECK(hio_get_status_flags(a) & L_O_NONBLOCK);
        int32_t val = 1;
        uint32_t size = 4;
        CHECK(!hio_setsockopt(a, 6, 1, &val, 4));
        val = 0;
        CHECK(!hio_getsockopt(a, 6, 1, &val, &size) && size == 4 && val == 1);
    }
    char data[8] = { 0 };
    hio_msg m = { .data = data, .len = 4 };
    CHECK(hio_recvmsg(a, &m, 64) == -L_EAGAIN);
    hio_msg tx = { .data = "ping", .len = 4, .name = type == 2 ? addr : NULL, .namelen = type == 2 ? len : 0 };
    CHECK(hio_sendmsg(c, &tx, 64) == 4);
    CHECK(hio_poll(a, L_POLLIN, 2000000000) & L_POLLIN);
    CHECK(hio_recvmsg(a, &m, 66) == 4 && !memcmp(data, "ping", 4));
    CHECK(hio_recvmsg(a, &m, 64) == 4);
    if (type == 1) {
        CHECK(!hio_shutdown(c, 1));
        CHECK(hio_poll(a, L_POLLIN, 2000000000) & L_POLLIN);
        CHECK(!hio_recvmsg(a, &m, 64));
        CHECK(!hio_close(a));
    }
    CHECK(!hio_close(c));
    CHECK(!hio_close(s));
}

TEST(inet_nonblocking_loopback)
{
    inet_loop(2, 1);
    inet_loop(2, 2);
    inet_loop(10, 1);
    inet_loop(10, 2);
}
#if defined(__linux__) || defined(_WIN32)
static int bind_inet(int kind, int reuse, uint8_t addr[16])
{
    int fd = (int)hio_socket(2, kind, 0);
    if (fd < 0)
        return fd;
    int64_t rc = reuse ? hio_setsockopt(fd, 1, 2, &reuse, 4) : 0;
    if (!rc)
        rc = hio_bind(fd, addr, 16);
    uint32_t n = 16;
    if (!rc)
        rc = hio_sockname(fd, false, addr, &n);
    if (!rc)
        return fd;
    hio_close(fd);
    return (int)rc;
}

TEST(inet_reuse_does_not_share_live_listeners)
{
    uint8_t addr[16] = { 2, 0, 0, 0, 127, 0, 0, 1 };
    int s = bind_inet(1, 1, addr);
    CHECK(s >= 0 && !hio_listen(s, 1));
    CHECK_EQ(bind_inet(1, 1, addr), -L_EADDRINUSE);
    int c = (int)hio_socket(2, 1, 0);
    CHECK(c >= 0 && !hio_connect(c, addr, 16));
    uint8_t peer[16];
    uint32_t n = 16;
    int a = (int)hio_accept(s, peer, &n, false);
    CHECK(a >= 0 && !hio_close(s));
    char data;
    hio_msg m = { .data = &data, .len = 1 };
    CHECK(!hio_shutdown(a, 1) && hio_poll(c, L_POLLIN, 1000000000) > 0 && !hio_recvmsg(c, &m, 64));
    CHECK(!hio_shutdown(c, 1) && hio_poll(a, L_POLLIN, 1000000000) > 0 && !hio_recvmsg(a, &m, 64));
    CHECK(!hio_close(a) && !hio_close(c));
    s = bind_inet(1, 1, addr);
    CHECK(s >= 0 && !hio_close(s));
}

TEST(inet_udp_reuse_needs_both_sockets)
{
    for (int mask = 0; mask < 4; mask++) {
        uint8_t addr[16] = { 2, 0, 0, 0, 127, 0, 0, 1 };
        int a = bind_inet(2, mask & 1, addr);
        CHECK(a >= 0);
        int b = bind_inet(2, mask >> 1, addr);
        CHECK(mask == 3 ? b >= 0 : b == -L_EADDRINUSE);
        if (b >= 0)
            CHECK_EQ(hio_close(b), 0);
        CHECK_EQ(hio_close(a), 0);
    }
}

TEST(inet_datagram_reports_original_length_and_connected_port_errors)
{
    uint8_t addr[16] = { 2, 0, 0, 0, 127, 0, 0, 1 };
    int s = bind_inet(2, 0, addr);
    CHECK(s >= 0);
    int value = 0;
    uint32_t size = 4;
    CHECK(!hio_getsockopt(s, 1, 38, &value, &size) && value == 17);
    CHECK(!hio_getsockopt(s, 1, 39, &value, &size) && value == 2);
    hio_msg tx = { .data = "ping", .len = 4, .name = addr, .namelen = 16 };
    CHECK_EQ(hio_sendmsg(s, &tx, 0), 4);
    CHECK(hio_poll(s, L_POLLIN, 1000000000) > 0);
    char data[2] = { 0 };
    hio_msg rx = { .data = data, .len = 1 };
    CHECK_EQ(hio_recvmsg(s, &rx, 0x60), 4);
    CHECK((rx.flags & 0x20) && data[0] == 'p' && !data[1]);
    uint8_t local[16] = { 2, 0, 0, 0, 127, 0, 0, 1 };
    int c = bind_inet(2, 0, local);
    CHECK(c >= 0 && !hio_close(s));
    CHECK_EQ(hio_sendmsg(c, &tx, 0), 4);
    hio_poll(c, L_POLLIN, 200000000);
    CHECK_EQ(hio_recvmsg(c, &rx, 64), -L_EAGAIN);
    CHECK_EQ(hio_connect(c, addr, 16), 0);
    tx.name = NULL;
    tx.namelen = 0;
    CHECK_EQ(hio_sendmsg(c, &tx, 0), 4);
    hio_poll(c, L_POLLIN, 1000000000);
    CHECK_EQ(hio_recvmsg(c, &rx, 64), -L_ECONNREFUSED);
    CHECK_EQ(hio_close(c), 0);
}
#endif
