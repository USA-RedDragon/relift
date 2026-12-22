/**
 * @file test_srv_ldn.c
 * @brief ldn:u as nn::ldn drives it: the state machine of a host and of a
 * station over a fake backend (create, scan, connect, a station joining and
 * leaving, the host going away, disconnect), the state change event, the
 * node update flags, and the offline answers.
 */
#include "tc.h"

#include "bsd_net.h"
#include "gdbstub.h"
#include "hos.h"
#include "ldn.h"
#include "services.h"

#include <relift/net.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { GET_STATE = 0, GET_INFO = 1, GET_IP = 2, GET_REASON = 3, GET_CONFIG = 5, ATTACH = 100, LATEST = 101,
       SCAN = 102, OPEN_AP = 200, CLOSE_AP = 201, CREATE = 202, DESTROY = 204, ADVERTISE = 206, OPEN_STA = 300,
       CLOSE_STA = 301, CONNECT = 302, DISCONNECT = 304, INIT_OLD = 400, FINALIZE = 401 };

/** @brief The fake backend: a network in memory, and what the service asked of it. */
typedef struct fake {
    ldn_backend b;
    ldn_change_fn *change;
    void *ctx;
    ldn_network_info net;
    int creates, destroys, connects, disconnects, advertises;
} fake;

static fake *g_fake;

static bool f_iface(ldn_backend *b, rl_net_iface *out)
{
    (void)b;
    *out = (rl_net_iface){ .name = "fixture-lan", .ip = 0x0a0d0001, .mask = 0xffffff00, .index = 17 };
    return true;
}

/** @brief A network another host offers, for scans and connects. */
static ldn_network_info offered(void)
{
    ldn_network_info n;
    memset(&n, 0, sizeof n);
    n.id.intent.local_communication_id = 0x0100abcd00000000ull;
    n.id.intent.scene_id = 7;
    n.ldn.node_count_max = 4;
    n.ldn.node_count = 1;
    n.ldn.nodes[0].ipv4 = 0x0a0d0002;
    n.ldn.nodes[0].is_connected = 1;
    strcpy(n.ldn.nodes[0].user_name, "host");
    return n;
}

static int f_scan(ldn_backend *b, uint16_t channel, const ldn_scan_filter *f, ldn_network_info *out, int max)
{
    (void)b;
    (void)channel;
    ldn_network_info n = offered();
    if (max < 1 || !rl_ldn_filter_match(f, &n))
        return 0;
    out[0] = n;
    return 1;
}

static uint32_t f_create(ldn_backend *b, const ldn_security_config *sec, const ldn_user_config *user,
                         const ldn_network_config *net, const void *adv, size_t adv_size)
{
    (void)sec;
    fake *f = (fake *)b;
    f->creates++;
    memset(&f->net, 0, sizeof f->net);
    f->net.id.intent = net->intent;
    f->net.ldn.node_count_max = net->node_count_max;
    f->net.ldn.node_count = 1;
    f->net.ldn.nodes[0].ipv4 = 0x0a0d0001;
    f->net.ldn.nodes[0].is_connected = 1;
    f->net.ldn.nodes[0].local_communication_version = net->local_communication_version;
    memcpy(f->net.ldn.nodes[0].user_name, user->user_name, 32);
    memcpy(f->net.ldn.advertise, adv, adv_size);
    f->net.ldn.advertise_size = (uint16_t)adv_size;
    f->change(f->ctx, &f->net, true, 0);
    return 0;
}

static void f_destroy(ldn_backend *b) { ((fake *)b)->destroys++; }

static void f_set_advertise(ldn_backend *b, const void *data, size_t size)
{
    (void)data;
    (void)size;
    ((fake *)b)->advertises++;
}

static uint32_t f_reject(ldn_backend *b, uint32_t ip)
{
    (void)b;
    (void)ip;
    return 0;
}

static uint32_t f_connect(ldn_backend *b, const ldn_network_info *info, const ldn_security_config *sec,
                          const ldn_user_config *user, uint16_t version)
{
    (void)sec;
    (void)version;
    fake *f = (fake *)b;
    f->connects++;
    f->net = *info;
    f->net.ldn.node_count = 2;
    f->net.ldn.nodes[1].ipv4 = 0x0a0d0001;
    f->net.ldn.nodes[1].node_id = 1;
    f->net.ldn.nodes[1].is_connected = 1;
    memcpy(f->net.ldn.nodes[1].user_name, user->user_name, 32);
    f->change(f->ctx, &f->net, true, 0);
    return 0;
}

static void f_disconnect(ldn_backend *b) { ((fake *)b)->disconnects++; }

static void f_free(ldn_backend *b)
{
    if (g_fake == (fake *)b)
        g_fake = NULL;
    free(b);
}

static ldn_backend *fake_factory(ldn_change_fn *change, void *ctx)
{
    fake *f = calloc(1, sizeof *f);
    f->b = (ldn_backend){ f_iface,   f_scan, f_create, f_destroy, f_set_advertise, f_reject, f_connect, f_disconnect,
                          f_free };
    f->change = change;
    f->ctx = ctx;
    g_fake = f;
    return &f->b;
}

/** @brief CHECK for helpers that return a value: records the failure and goes on. */
#define NEED(cond)                                                                                                     \
    do {                                                                                                               \
        if (!(cond))                                                                                                   \
            t_fail(__FILE__, __LINE__, #cond, 0, 0, 0);                                                                \
    } while (0)
/** @brief CHECK_EQ for helpers that return a value. */
#define NEED_EQ(a, b) NEED((unsigned long long)(a) == (unsigned long long)(b))

typedef struct fx {
    rl_ctx *c;
    uint64_t heap;
    tc_obj u;
    uint32_t event;
} fx;

/** @brief Opens ldn:u, creates the local communication service, attaches the event and initializes. */
static fx open_ldn(ldn_backend_factory *factory)
{
    fx f;
    memset(&f, 0, sizeof f);
    rl_ldn_set_backend_factory(factory);
    f.c = t_boot(NULL);
    f.heap = t_heap(f.c, 0x200000);
    tc_obj s = tc_open_service(f.c, f.heap, "ldn:u");
    NEED(s.handle != 0);
    NEED_EQ(tc_to_domain(f.c, &s), 0);
    NEED_EQ(tc_sub(f.c, s, tc_new(0), &f.u), 0);
    tc_res r = tc_send(f.c, f.u, tc_new(ATTACH));
    NEED_EQ(r.result, 0);
    NEED_EQ(r.ncopy, 1);
    f.event = r.copy[0];
    return f;
}

/** @brief Reads and clears the state change event. */
static bool take_event(fx f)
{
    hos_lock();
    hos_revent *e = (hos_revent *)hos_handle_get(f.event, KOBJ_READABLE_EVENT);
    hos_unlock();
    NEED(e != NULL);
    bool was = e->signaled;
    rl_hos_event_clear(e);
    hos_kobj_unref(&e->obj);
    return was;
}

static uint32_t state(fx f)
{
    tc_res r = tc_send(f.c, f.u, tc_new(GET_STATE));
    NEED_EQ(r.result, 0);
    return tc_u32(&r, 0);
}

#define INFO_BUF(f) ((f).heap + 0x100000)
#define UPD_BUF(f) ((f).heap + 0x101000)

static uint32_t create(fx f, uint8_t nodes)
{
    struct {
        ldn_security_config sec;
        ldn_user_config user;
        uint32_t pad;
        ldn_network_config net;
    } in;
    memset(&in, 0, sizeof in);
    in.sec.mode = 1;
    strcpy(in.user.user_name, "me");
    in.net.intent.local_communication_id = 0x0100abcd00000000ull;
    in.net.node_count_max = nodes;
    in.net.local_communication_version = 3;
    tc_req q = tc_new(CREATE);
    tc_put(&q, &in, sizeof in);
    return tc_send(f.c, f.u, q).result;
}

static tc_res get_info(fx f)
{
    tc_req q = tc_new(GET_INFO);
    q.nc = 1;
    q.c_addr[0] = INFO_BUF(f);
    q.c_size[0] = sizeof(ldn_network_info);
    return tc_send(f.c, f.u, q);
}

static ldn_network_info *info_at(fx f) { return (ldn_network_info *)(void *)(t_mem() + INFO_BUF(f)); }

/** @brief GetNetworkInfoLatestUpdate with room for 8 updates; the update bytes land at UPD_BUF. */
static uint32_t latest(fx f)
{
    tc_req q = tc_new(LATEST);
    q.nc = 2;
    q.c_addr[0] = INFO_BUF(f);
    q.c_size[0] = sizeof(ldn_network_info);
    q.c_addr[1] = UPD_BUF(f);
    q.c_size[1] = 64;
    return tc_send(f.c, f.u, q).result;
}

static uint8_t update_of(fx f, int node) { return t_mem()[UPD_BUF(f) + 8 * (uint64_t)node]; }

static tc_res scan(fx f, uint32_t flags, uint64_t lcid)
{
    struct {
        uint16_t channel;
        uint8_t pad[6];
        ldn_scan_filter filter;
    } in;
    memset(&in, 0, sizeof in);
    in.filter.flags = flags;
    in.filter.id.intent.local_communication_id = lcid;
    tc_req q = tc_new(SCAN);
    tc_put(&q, &in, sizeof in);
    q.nb = 1;
    q.b_addr[0] = INFO_BUF(f);
    q.b_size[0] = 4 * sizeof(ldn_network_info);
    return tc_send(f.c, f.u, q);
}

static uint32_t connect_to(fx f, const ldn_network_info *n)
{
    memcpy(t_mem() + INFO_BUF(f) + 0x2000, n, sizeof *n);
    struct {
        ldn_security_config sec;
        ldn_user_config user;
        uint32_t version;
        uint32_t option;
    } in;
    memset(&in, 0, sizeof in);
    in.sec.mode = 1;
    strcpy(in.user.user_name, "guest");
    in.version = 3;
    tc_req q = tc_new(CONNECT);
    tc_put(&q, &in, sizeof in);
    q.nx = 1;
    q.x_addr[0] = INFO_BUF(f) + 0x2000;
    q.x_size[0] = sizeof *n;
    return tc_send(f.c, f.u, q).result;
}

#ifdef RL_DEBUG_STUB
struct network_log {
    bool saw_info, leaked_name, leaked_session;
};

static void capture_network_log(void *user, const char *tag, const char *msg)
{
    struct network_log *log = user;
    if (strcmp(tag, "ldn") != 0)
        return;
    log->saw_info |= strstr(msg, "GetNetworkInfo") != NULL;
    log->leaked_name |= strstr(msg, "74=6d 75=65") != NULL;
    log->leaked_session |= strstr(msg, "10=ab 11=cd") != NULL;
}

TEST(ldn_network_info_trace_excludes_identity)
{
    fx f = open_ldn(fake_factory);
    CHECK_EQ(tc_cmd(f.c, f.u, INIT_OLD), 0);
    CHECK_EQ(tc_cmd(f.c, f.u, OPEN_AP), 0);
    CHECK_EQ(create(f, 4), 0);
    g_fake->net.id.session_id[0] = 0xab;
    g_fake->net.id.session_id[1] = 0xcd;
    g_fake->change(g_fake->ctx, &g_fake->net, true, 0);

    struct network_log log = { 0 };
    bool old_trace = rl_cfg()->trace_os;
    int old_level = rl_cfg()->log_level;
    rl_cfg()->trace_os = true;
    rl_cfg()->log_level = RL_LOG_INFO;
    rl_log_tee(capture_network_log, &log);
    CHECK_EQ(get_info(f).result, 0);
    rl_log_tee(NULL, NULL);
    rl_cfg()->log_level = old_level;
    rl_cfg()->trace_os = old_trace;

    CHECK(strcmp(info_at(f)->ldn.nodes[0].user_name, "me") == 0);
    CHECK_EQ(info_at(f)->id.session_id[0], 0xab);
    CHECK_EQ(info_at(f)->id.session_id[1], 0xcd);
    CHECK(log.saw_info);
    CHECK(!log.leaked_name);
    CHECK(!log.leaked_session);
    CHECK_EQ(tc_cmd(f.c, f.u, FINALIZE), 0);
    rl_ldn_set_backend_factory(NULL);
}
#endif


TEST(ldn_host_creates_a_network_that_stations_join_and_leave)
{
    fx f = open_ldn(fake_factory);
    CHECK_EQ(state(f), LDN_STATE_NONE);
    CHECK_EQ(tc_cmd(f.c, f.u, OPEN_AP), LDN_RESULT_INVALID_STATE);
    CHECK_EQ(tc_cmd(f.c, f.u, INIT_OLD), 0);
    CHECK_EQ(state(f), LDN_STATE_INITIALIZED);
    CHECK(take_event(f));
    CHECK_EQ(tc_cmd(f.c, f.u, INIT_OLD), LDN_RESULT_INVALID_STATE);
    CHECK_EQ(create(f, 4), LDN_RESULT_INVALID_STATE);
    CHECK_EQ(get_info(f).result, LDN_RESULT_INVALID_STATE);

    CHECK_EQ(tc_cmd(f.c, f.u, OPEN_AP), 0);
    CHECK_EQ(state(f), LDN_STATE_ACCESS_POINT);
    CHECK(take_event(f));
    memcpy(t_mem() + UPD_BUF(f), "advert", 6);
    tc_req q = tc_new(ADVERTISE);
    q.na = 1;
    q.a_addr[0] = UPD_BUF(f);
    q.a_size[0] = 6;
    CHECK_EQ(tc_send(f.c, f.u, q).result, 0);
    CHECK_EQ(create(f, 9), LDN_RESULT_INVALID_ARGUMENT);
    CHECK_EQ(create(f, 4), 0);
    CHECK_EQ(g_fake->creates, 1);
    CHECK_EQ(state(f), LDN_STATE_ACCESS_POINT_CREATED);
    CHECK(take_event(f));
    CHECK_EQ(get_info(f).result, 0);
    CHECK_EQ(info_at(f)->ldn.node_count, 1);
    CHECK_EQ(info_at(f)->ldn.advertise_size, 6);
    CHECK(memcmp(info_at(f)->ldn.advertise, "advert", 6) == 0);
    CHECK(strcmp(info_at(f)->ldn.nodes[0].user_name, "me") == 0);
    tc_res r = tc_send(f.c, f.u, tc_new(GET_IP));
    CHECK_EQ(r.result, 0);
    CHECK_EQ(tc_u32(&r, 0), 0x0a0d0001u);
    CHECK_EQ(tc_u32(&r, 4), 0xffffff00u);
    r = tc_send(f.c, f.u, tc_new(GET_CONFIG));
    CHECK_EQ(r.result, 0);
    CHECK_EQ(tc_u64(&r, 0), 0x0100abcd00000000ull);
    CHECK_EQ(tc_u32(&r, 0x10) >> 16 & 0xff, 4);
    rl_net_iface iface;
    CHECK(rl_ldn_route(NULL, &iface));
    CHECK_EQ(iface.ip, 0x0a0d0001u);
    CHECK_EQ(latest(f), 0);
    CHECK_EQ(update_of(f, 0), LDN_NODE_CONNECT);

    g_fake->net.ldn.nodes[1].is_connected = 1;
    g_fake->net.ldn.node_count = 2;
    g_fake->change(g_fake->ctx, &g_fake->net, true, 0);
    CHECK(take_event(f));
    CHECK_EQ(latest(f), 0);
    CHECK_EQ(update_of(f, 0), 0);
    CHECK_EQ(update_of(f, 1), LDN_NODE_CONNECT);
    CHECK_EQ(info_at(f)->ldn.node_count, 2);
    g_fake->net.ldn.nodes[1].is_connected = 0;
    g_fake->net.ldn.node_count = 1;
    g_fake->change(g_fake->ctx, &g_fake->net, true, 0);
    CHECK_EQ(latest(f), 0);
    CHECK_EQ(update_of(f, 1), LDN_NODE_DISCONNECT);
    CHECK_EQ(state(f), LDN_STATE_ACCESS_POINT_CREATED);

    CHECK_EQ(tc_cmd(f.c, f.u, DESTROY), 0);
    CHECK_EQ(g_fake->destroys, 1);
    CHECK_EQ(state(f), LDN_STATE_ACCESS_POINT);
    CHECK(!rl_ldn_route(NULL, &iface));
    r = tc_send(f.c, f.u, tc_new(GET_REASON));
    CHECK_EQ(tc_u32(&r, 0) & 0xffff, LDN_DESTROYED_BY_USER);
    CHECK_EQ(tc_cmd(f.c, f.u, DESTROY), LDN_RESULT_INVALID_STATE);
    CHECK_EQ(tc_cmd(f.c, f.u, CLOSE_AP), 0);
    CHECK_EQ(state(f), LDN_STATE_INITIALIZED);
    CHECK_EQ(tc_cmd(f.c, f.u, FINALIZE), 0);
    CHECK_EQ(state(f), LDN_STATE_NONE);
    CHECK(g_fake == NULL);
    rl_ldn_set_backend_factory(NULL);
}

TEST(ldn_station_scans_connects_and_goes_back_to_station_when_the_host_leaves)
{
    fx f = open_ldn(fake_factory);
    CHECK_EQ(tc_cmd(f.c, f.u, INIT_OLD), 0);
    CHECK_EQ(tc_cmd(f.c, f.u, OPEN_STA), 0);
    CHECK_EQ(state(f), LDN_STATE_STATION);
    tc_res r = scan(f, LDN_FILTER_LOCAL_COMMUNICATION_ID, 0x0100abcd00000000ull);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(tc_u32(&r, 0), 1);
    CHECK(strcmp(info_at(f)->ldn.nodes[0].user_name, "host") == 0);
    r = scan(f, LDN_FILTER_LOCAL_COMMUNICATION_ID, 0x0100000000000001ull);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(tc_u32(&r, 0), 0);
    CHECK_EQ(scan(f, 0x40, 0).result, LDN_RESULT_INVALID_ARGUMENT);

    ldn_network_info n = offered();
    take_event(f);
    CHECK_EQ(connect_to(f, &n), 0);
    CHECK_EQ(state(f), LDN_STATE_STATION_CONNECTED);
    CHECK(take_event(f));
    CHECK_EQ(get_info(f).result, 0);
    CHECK_EQ(info_at(f)->ldn.node_count, 2);
    CHECK(strcmp(info_at(f)->ldn.nodes[1].user_name, "guest") == 0);
    CHECK_EQ(connect_to(f, &n), LDN_RESULT_INVALID_STATE);
    CHECK_EQ(tc_cmd(f.c, f.u, DISCONNECT), 0);
    CHECK_EQ(g_fake->disconnects, 1);
    CHECK_EQ(state(f), LDN_STATE_STATION);

    CHECK_EQ(connect_to(f, &n), 0);
    CHECK_EQ(state(f), LDN_STATE_STATION_CONNECTED);
    ldn_network_info gone;
    memset(&gone, 0, sizeof gone);
    take_event(f);
    g_fake->change(g_fake->ctx, &gone, false, LDN_DISCONNECT_SIGNAL_LOST);
    CHECK(take_event(f));
    CHECK_EQ(state(f), LDN_STATE_STATION);
    r = tc_send(f.c, f.u, tc_new(GET_REASON));
    CHECK_EQ(tc_u32(&r, 0) & 0xffff, LDN_DISCONNECT_SIGNAL_LOST);
    rl_net_iface iface;
    CHECK(!rl_ldn_route(NULL, &iface));
    CHECK_EQ(tc_cmd(f.c, f.u, CLOSE_STA), 0);
    CHECK_EQ(state(f), LDN_STATE_INITIALIZED);
    CHECK_EQ(tc_cmd(f.c, f.u, CLOSE_STA), LDN_RESULT_INVALID_STATE);
    rl_ldn_set_backend_factory(NULL);
}

TEST(ldn_offline_finds_no_one_and_cannot_host_or_join)
{
    fx f = open_ldn(rl_ldn_offline_backend);
    CHECK_EQ(tc_cmd(f.c, f.u, INIT_OLD), 0);
    CHECK_EQ(tc_cmd(f.c, f.u, OPEN_STA), 0);
    tc_res r = scan(f, 0, 0);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(tc_u32(&r, 0), 0);
    ldn_network_info n = offered();
    CHECK_EQ(connect_to(f, &n), LDN_RESULT_CONNECT_NOT_FOUND);
    CHECK_EQ(state(f), LDN_STATE_STATION);
    CHECK_EQ(tc_cmd(f.c, f.u, CLOSE_STA), 0);
    CHECK_EQ(tc_cmd(f.c, f.u, OPEN_AP), 0);
    CHECK_EQ(create(f, 4), LDN_RESULT_DEVICE_NOT_AVAILABLE);
    CHECK_EQ(state(f), LDN_STATE_ACCESS_POINT);
    CHECK_EQ(tc_cmd(f.c, f.u, FINALIZE), 0);
    CHECK_EQ(state(f), LDN_STATE_NONE);
    rl_ldn_set_backend_factory(NULL);
}

/** @brief bsd:u, as a game uses it on the local network. */
typedef struct net {
    rl_ctx *c;
    tc_obj s;
    uint64_t at;
} net;

enum { B_SOCKET = 2, B_POLL = 6, B_RECVFROM = 9, B_SEND = 10, B_SENDTO = 11, B_ACCEPT = 12, B_BIND = 13,
       B_CONNECT = 14, B_LISTEN = 18, B_RECV = 8, B_CLOSE = 26 };
enum { E_NETUNREACH = 101 };

#define N_A(k) (k.at)
#define N_ADDR(k) (k.at + 0x1000)
#define N_B(k) (k.at + 0x2000)
#define N_FROM(k) (k.at + 0x3000)

static net open_bsd(fx f)
{
    net k = { f.c, tc_open_service(f.c, f.heap + 0x120000, "bsd:u"), f.heap + 0x130000 };
    NEED(k.s.handle != 0);
    return k;
}

static void put_sockaddr(uint64_t at, uint32_t ip, uint16_t port)
{
    uint8_t *p = t_mem() + at;
    memset(p, 0, 16);
    p[0] = 16;
    p[1] = 2;
    p[2] = (uint8_t)(port >> 8);
    p[3] = (uint8_t)port;
    p[4] = (uint8_t)(ip >> 24);
    p[5] = (uint8_t)(ip >> 16);
    p[6] = (uint8_t)(ip >> 8);
    p[7] = (uint8_t)ip;
}

/** @brief Result word ret, errno in *e. */
static int32_t bsd_ret(tc_res r, int32_t *e)
{
    if (e)
        *e = r.result ? -1 : (int32_t)tc_u32(&r, 4);
    return r.result ? -1 : (int32_t)tc_u32(&r, 0);
}

static int32_t b_socket(net k, uint32_t type)
{
    tc_req q = tc_new(B_SOCKET);
    tc_put32(&q, 2);
    tc_put32(&q, type);
    tc_put32(&q, 0);
    return bsd_ret(tc_send(k.c, k.s, q), NULL);
}

static int32_t b_addr_op(net k, uint32_t cmd, int32_t fd, uint32_t ip, uint16_t port, int32_t *e)
{
    put_sockaddr(N_ADDR(k), ip, port);
    tc_req q = tc_new(cmd);
    tc_put32(&q, (uint32_t)fd);
    q.na = 1;
    q.a_addr[0] = N_ADDR(k);
    q.a_size[0] = 16;
    return bsd_ret(tc_send(k.c, k.s, q), e);
}

static int32_t b_fd_op(net k, uint32_t cmd, int32_t fd, int32_t arg)
{
    tc_req q = tc_new(cmd);
    tc_put32(&q, (uint32_t)fd);
    tc_put32(&q, (uint32_t)arg);
    return bsd_ret(tc_send(k.c, k.s, q), NULL);
}

static int32_t b_sendto(net k, int32_t fd, const char *text, uint32_t ip, uint16_t port, int32_t *e)
{
    memcpy(t_mem() + N_A(k), text, strlen(text));
    put_sockaddr(N_ADDR(k), ip, port);
    tc_req q = tc_new(B_SENDTO);
    tc_put32(&q, (uint32_t)fd);
    tc_put32(&q, 0);
    q.na = 2;
    q.a_addr[0] = N_A(k);
    q.a_size[0] = strlen(text);
    q.a_addr[1] = N_ADDR(k);
    q.a_size[1] = 16;
    return bsd_ret(tc_send(k.c, k.s, q), e);
}

static int32_t b_send(net k, int32_t fd, const char *text)
{
    memcpy(t_mem() + N_A(k), text, strlen(text));
    tc_req q = tc_new(B_SEND);
    tc_put32(&q, (uint32_t)fd);
    tc_put32(&q, 0);
    q.na = 1;
    q.a_addr[0] = N_A(k);
    q.a_size[0] = strlen(text);
    return bsd_ret(tc_send(k.c, k.s, q), NULL);
}

/** @brief Polls one descriptor for input for up to ms; true when it has some. */
static bool b_readable(net k, int32_t fd, int32_t ms)
{
    uint32_t *in = (uint32_t *)(void *)(t_mem() + N_A(k));
    in[0] = (uint32_t)fd;
    in[1] = 1;
    tc_req q = tc_new(B_POLL);
    tc_put32(&q, 1);
    tc_put32(&q, (uint32_t)ms);
    q.na = 1;
    q.a_addr[0] = N_A(k);
    q.a_size[0] = 8;
    q.nb = 1;
    q.b_addr[0] = N_B(k);
    q.b_size[0] = 8;
    return bsd_ret(tc_send(k.c, k.s, q), NULL) == 1;
}

/** @brief Receives into N_B (and the sender into N_FROM); returns the size, NUL terminated. */
static int32_t b_recvfrom(net k, int32_t fd)
{
    tc_req q = tc_new(B_RECVFROM);
    tc_put32(&q, (uint32_t)fd);
    tc_put32(&q, 0);
    q.nb = 2;
    q.b_addr[0] = N_B(k);
    q.b_size[0] = 255;
    q.b_addr[1] = N_FROM(k);
    q.b_size[1] = 16;
    int32_t n = bsd_ret(tc_send(k.c, k.s, q), NULL);
    t_mem()[N_B(k) + (n > 0 ? (uint64_t)n : 0)] = 0;
    return n;
}

static const char *b_text(net k) { return (const char *)(t_mem() + N_B(k)); }

static uint32_t b_from_ip(net k)
{
    const uint8_t *p = t_mem() + N_FROM(k);
    return (uint32_t)p[4] << 24 | (uint32_t)p[5] << 16 | (uint32_t)p[6] << 8 | p[7];
}

static uint16_t b_from_port(net k)
{
    const uint8_t *p = t_mem() + N_FROM(k);
    return (uint16_t)(p[2] << 8 | p[3]);
}

static int32_t b_accept(net k, int32_t fd)
{
    tc_req q = tc_new(B_ACCEPT);
    tc_put32(&q, (uint32_t)fd);
    q.nb = 1;
    q.b_addr[0] = N_FROM(k);
    q.b_size[0] = 16;
    return bsd_ret(tc_send(k.c, k.s, q), NULL);
}

/** @brief Datagrams and streams to addresses outside the network are unreachable. */
static void check_closed_route(net k, uint32_t inside_not_node)
{
    int32_t u = b_socket(k, 2), t = b_socket(k, 1), e;
    NEED_EQ(b_sendto(k, u, "x", inside_not_node, 7000, &e), -1);
    NEED_EQ(e, E_NETUNREACH);
    NEED_EQ(b_sendto(k, u, "x", 0x08080808, 53, &e), -1);
    NEED_EQ(e, E_NETUNREACH);
    NEED_EQ(b_addr_op(k, B_CONNECT, t, inside_not_node, 7001, &e), -1);
    NEED_EQ(e, E_NETUNREACH);
    NEED_EQ(b_addr_op(k, B_CONNECT, t, 0x01010101, 443, &e), -1);
    NEED_EQ(e, E_NETUNREACH);
    b_fd_op(k, B_CLOSE, u, 0);
    b_fd_op(k, B_CLOSE, t, 0);
}

TEST(ldn_route_reaches_only_the_members_of_the_network)
{
    fx f = open_ldn(fake_factory);
    net k = open_bsd(f);
    int32_t u = b_socket(k, 2), e;
    CHECK_EQ(b_sendto(k, u, "x", 0x0a0d0002, 7000, &e), -1);
    CHECK_EQ(e, E_NETUNREACH);
    CHECK_EQ(tc_cmd(f.c, f.u, INIT_OLD), 0);
    CHECK_EQ(tc_cmd(f.c, f.u, OPEN_AP), 0);
    CHECK_EQ(create(f, 4), 0);
    check_closed_route(k, 0x0a0d0009);
    CHECK_EQ(b_addr_op(k, B_BIND, b_socket(k, 2), 0x0a0d0001, 7100, &e), 0);
    CHECK_EQ(b_addr_op(k, B_BIND, b_socket(k, 2), 0x0a0d0003, 7100, &e), -1);
    CHECK_EQ(tc_cmd(f.c, f.u, DESTROY), 0);
    CHECK_EQ(b_addr_op(k, B_BIND, b_socket(k, 2), 0x0a0d0001, 7101, &e), -1);
    rl_ldn_set_backend_factory(NULL);
}

typedef struct broadcast_transport {
    bsd_addr bind, dest;
    rl_net_iface iface;
    size_t size;
    uint8_t payload[4];
    unsigned opened, sent, closed;
    bool echoed;
} broadcast_transport;

static void *broadcast_open(void *ctx, uint32_t ip, uint16_t port, const rl_net_iface *iface)
{
    broadcast_transport *b = ctx;
    if (iface)
        b->iface = *iface;
    b->bind = (bsd_addr){ ip, port };
    b->opened++;
    return b;
}

static long broadcast_send(void *sock, const void *data, size_t size, uint32_t ip, uint16_t port)
{
    broadcast_transport *b = sock;
    b->dest = (bsd_addr){ ip, port };
    b->size = size;
    b->sent++;
    if (size > sizeof b->payload)
        return RL_NET_FAILED;
    memcpy(b->payload, data, size);
    return (long)size;
}

static long broadcast_recv(void *sock, void *buf, size_t cap, uint32_t *ip, uint16_t *port)
{
    broadcast_transport *b = sock;
    if (!b->sent || b->echoed || b->size > sizeof b->payload || b->size > cap)
        return RL_NET_AGAIN;
    b->echoed = true;
    memcpy(buf, b->payload, b->size);
    *ip = 0x0a0d0001;
    *port = b->bind.port;
    return (long)b->size;
}

static void broadcast_close(void *sock) { ((broadcast_transport *)sock)->closed++; }

/** @brief A broadcast reaches the sender's own sockets on its port too, from the process's network address, as a console's does. */
TEST(ldn_broadcast_comes_back_to_the_sender)
{
    broadcast_transport b = {0};
    const bsd_udp_transport udp = { &b, broadcast_open, broadcast_send, broadcast_recv, broadcast_close };
    fx f = open_ldn(fake_factory);
    net k = { f.c, {0}, f.heap + 0x130000 };
    rl_ipc_object *client = rl_srv_bsd_client(&udp);
    CHECK(client != NULL);
    rl_result rc = rl_ipc_session_open(client, &k.s.handle);
    rl_ipc_object_unref(client);
    CHECK_EQ(rc, 0);
    CHECK_EQ(tc_cmd(f.c, f.u, INIT_OLD), 0);
    CHECK_EQ(tc_cmd(f.c, f.u, OPEN_AP), 0);
    CHECK_EQ(create(f, 4), 0);
    int32_t u = b_socket(k, 2), e;
    CHECK_EQ(b_addr_op(k, B_BIND, u, 0, 7200, &e), 0);
    CHECK_EQ(b_sendto(k, u, "seek", 0x0a0d00ff, 7200, &e), 4);
    CHECK_EQ(e, 0);
    CHECK_EQ(b.opened, 1);
    CHECK_EQ(b.bind.ip, 0);
    CHECK_EQ(b.bind.port, 7200);
    CHECK(strcmp(b.iface.name, "fixture-lan") == 0);
    CHECK_EQ(b.iface.ip, 0x0a0d0001u);
    CHECK_EQ(b.iface.index, 17);
    CHECK_EQ(b.sent, 1);
    CHECK_EQ(b.dest.ip, 0x0a0d00ffu);
    CHECK_EQ(b.dest.port, 7200);
    CHECK_EQ(b.size, 4);
    CHECK(memcmp(b.payload, "seek", 4) == 0);
    CHECK(b_readable(k, u, 0));
    CHECK(b.echoed);
    CHECK_EQ(b_recvfrom(k, u), 4);
    CHECK(strcmp(b_text(k), "seek") == 0);
    CHECK_EQ(b_from_ip(k), 0x0a0d0001u);
    CHECK_EQ(b_from_port(k), 7200);
    CHECK(!b_readable(k, u, 0));
    CHECK_EQ(b_fd_op(k, B_CLOSE, u, 0), 0);
    CHECK_EQ(b.closed, 1);
    CHECK_EQ(tc_cmd(f.c, f.u, DESTROY), 0);
    rl_ldn_set_backend_factory(NULL);
}

static fx open_lan(void)
{
#if defined(_WIN32)
    _putenv_s("RELIFT_NET", "lan");
#else
    setenv("RELIFT_NET", "lan", 1);
#endif
    rl_switch_declare_settings();
    return open_ldn(NULL);
}

TEST(ldn_broadcast_uses_selected_interface)
{
    if (!T_PREREQUISITE("RELIFT_LDN_EGRESS_TEST is set", getenv("RELIFT_LDN_EGRESS_TEST") != NULL))
        return;
    fx f = open_lan();
    CHECK_EQ(tc_cmd(f.c, f.u, INIT_OLD), 0);
    CHECK_EQ(tc_cmd(f.c, f.u, OPEN_STA), 0);
    CHECK_EQ(scan(f, LDN_FILTER_LOCAL_COMMUNICATION_ID, 0x0100abcd00000000ull).result, 0);
    CHECK_EQ(tc_cmd(f.c, f.u, CLOSE_STA), 0);
    CHECK_EQ(tc_cmd(f.c, f.u, OPEN_AP), 0);
    CHECK_EQ(create(f, 4), 0);
    net k = open_bsd(f);
    int32_t u = b_socket(k, 2), e;
    CHECK_EQ(b_addr_op(k, B_BIND, u, 0, 7200, &e), 0);
    CHECK_EQ(b_sendto(k, u, "seek", 0xffffffff, 7200, &e), 4);
    CHECK_EQ(e, 0);
    CHECK_EQ(tc_cmd(f.c, f.u, DESTROY), 0);
    CHECK_EQ(tc_cmd(f.c, f.u, FINALIZE), 0);
}

static void sleep_ms(long ms)
{
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

/** @brief Nodes of the network the process is in, 0 when in none. */
static int node_count(fx f)
{
    tc_res r = get_info(f);
    return r.result ? 0 : info_at(f)->ldn.node_count;
}

/**
 * @brief Two processes on a network, through ldn:u with net.mode lan: RELIFT_LDN_PAIR=host hosts a network
 * and waits for a station to join and leave; RELIFT_LDN_PAIR=station finds it, joins and leaves. Without the
 * variable it does nothing (tools/ldn_pair.sh runs it in two network namespaces).
 */
TEST(ldn_pair_hosts_or_joins_a_network_of_another_process)
{
    const char *role = getenv("RELIFT_LDN_PAIR");
    if (!T_PREREQUISITE("RELIFT_LDN_PAIR is set", role != NULL))
        return;
    fx f = open_lan();
    CHECK_EQ(tc_cmd(f.c, f.u, INIT_OLD), 0);
    net k = open_bsd(f);
    if (strcmp(role, "host") == 0) {
        CHECK_EQ(tc_cmd(f.c, f.u, OPEN_AP), 0);
        CHECK_EQ(create(f, 4), 0);
        CHECK_EQ(state(f), LDN_STATE_ACCESS_POINT_CREATED);
        int32_t u = b_socket(k, 2), l = b_socket(k, 1);
        CHECK_EQ(b_addr_op(k, B_BIND, u, 0, 7000, NULL), 0);
        CHECK_EQ(b_addr_op(k, B_BIND, l, 0, 7001, NULL), 0);
        CHECK_EQ(b_fd_op(k, B_LISTEN, l, 4), 0);
        b_readable(k, u, 0);
        b_readable(k, l, 0);
        int i = 0;
        while (node_count(f) < 2 && i++ < 300)
            sleep_ms(50);
        CHECK_EQ(node_count(f), 2);
        CHECK(strcmp(info_at(f)->ldn.nodes[1].user_name, "guest") == 0);
        uint32_t peer = info_at(f)->ldn.nodes[1].ipv4;
        t_note("ldn pair: host saw %s join\n", info_at(f)->ldn.nodes[1].user_name);
        CHECK(b_readable(k, u, 5000));
        CHECK_EQ(b_recvfrom(k, u), 4);
        CHECK(strcmp(b_text(k), "ping") == 0);
        CHECK_EQ(b_from_ip(k), peer);
        CHECK_EQ(b_sendto(k, u, "pong", peer, b_from_port(k), NULL), 4);
        CHECK(b_readable(k, u, 5000));
        CHECK_EQ(b_recvfrom(k, u), 5);
        CHECK(strcmp(b_text(k), "bcast") == 0);
        CHECK(b_readable(k, l, 5000));
        int32_t a = b_accept(k, l);
        CHECK(a >= 0);
        CHECK(b_readable(k, a, 5000));
        CHECK_EQ(b_recvfrom(k, a), 5);
        CHECK(strcmp(b_text(k), "hello") == 0);
        CHECK_EQ(b_send(k, a, "world"), 5);
        t_note("ldn pair: host exchanged datagrams and a stream with %08x\n", peer);
        check_closed_route(k, 0x0a0d0003);
        i = 0;
        while (node_count(f) == 2 && i++ < 300)
            sleep_ms(50);
        CHECK_EQ(node_count(f), 1);
        t_note("ldn pair: host saw the station leave\n");
        int32_t e;
        CHECK_EQ(b_sendto(k, u, "late", peer, 7000, &e), -1);
        CHECK_EQ(e, E_NETUNREACH);
        CHECK_EQ(tc_cmd(f.c, f.u, DESTROY), 0);
    } else {
        CHECK_EQ(tc_cmd(f.c, f.u, OPEN_STA), 0);
        tc_res r;
        int i = 0;
        do
            r = scan(f, LDN_FILTER_LOCAL_COMMUNICATION_ID, 0x0100abcd00000000ull);
        while (r.result == 0 && tc_u32(&r, 0) == 0 && i++ < 10);
        CHECK_EQ(r.result, 0);
        CHECK_EQ(tc_u32(&r, 0), 1);
        ldn_network_info n = *info_at(f);
        t_note("ldn pair: station found %s at %08x\n", n.ldn.nodes[0].user_name, n.ldn.nodes[0].ipv4);
        CHECK_EQ(connect_to(f, &n), 0);
        CHECK_EQ(state(f), LDN_STATE_STATION_CONNECTED);
        CHECK_EQ(node_count(f), 2);
        tc_res ip = tc_send(f.c, f.u, tc_new(GET_IP));
        CHECK_EQ(ip.result, 0);
        uint32_t me = tc_u32(&ip, 0), mask = tc_u32(&ip, 4), host = n.ldn.nodes[0].ipv4;
        t_note("ldn pair: station joined as %08x\n", me);
        int32_t u = b_socket(k, 2), t = b_socket(k, 1);
        CHECK_EQ(b_sendto(k, u, "ping", host, 7000, NULL), 4);
        CHECK(b_readable(k, u, 5000));
        CHECK_EQ(b_recvfrom(k, u), 4);
        CHECK(strcmp(b_text(k), "pong") == 0);
        CHECK_EQ(b_from_ip(k), host);
        CHECK_EQ(b_sendto(k, u, "bcast", me | ~mask, 7000, NULL), 5);
        CHECK_EQ(b_addr_op(k, B_CONNECT, t, host, 7001, NULL), 0);
        CHECK_EQ(b_send(k, t, "hello"), 5);
        CHECK(b_readable(k, t, 5000));
        CHECK_EQ(b_recvfrom(k, t), 5);
        CHECK(strcmp(b_text(k), "world") == 0);
        t_note("ldn pair: station exchanged datagrams and a stream with %08x\n", host);
        check_closed_route(k, 0x0a0d0003);
        CHECK_EQ(tc_cmd(f.c, f.u, DISCONNECT), 0);
        int32_t e;
        CHECK_EQ(b_sendto(k, u, "late", host, 7000, &e), -1);
        CHECK_EQ(e, E_NETUNREACH);
    }
    CHECK_EQ(tc_cmd(f.c, f.u, FINALIZE), 0);
}
