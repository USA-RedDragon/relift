/**
 * @file test_mach_ports.c
 * @brief The task's port name space and the port traps against what the Mac answers (runtime/tools/macos/ports.c and
 * traps1.c on Mac14,3, macOS 26.4.1, outputs in ports.txt and traps1.txt): user references, pegging at 0xffff, dead
 * names, port sets, construct and destruct, guards, attributes, the trap target check and the errors of each call.
 */
#include "mac_priv.h"
#include "mach_ipc.h"
#include "runner.h"

#include <string.h>
#ifndef _WIN32
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

enum {
    KR_OK = 0,
    KR_ALREADY_IN_SET = 11,
    KR_NOT_IN_SET = 12,
    KR_NAME_EXISTS = 13,
    KR_INVALID_NAME = 15,
    KR_INVALID_RIGHT = 17,
    KR_INVALID_VALUE = 18,
    KR_INVALID_CAPABILITY = 20,
    KR_RIGHT_EXISTS = 21,
    KR_INVALID_ARGUMENT = 4,
    KR_FAILURE = 5,
    KR_DENIED = 53,
    KR_MEMORY_ERROR = 10,
    T_RECV = 0x20000,
    T_SEND_RECV = 0x30000,
    T_SEND = 0x10000,
    T_DEAD = 0x100000,
    T_PSET = 0x80000,
};

static uint32_t urefs(uint32_t name, uint32_t right)
{
    uint32_t n = 0xdead;
    if (mac_ipc_get_refs(name, right, &n) != KR_OK)
        return 0xffffffffu;
    return n;
}

static uint32_t type_of(uint32_t name)
{
    uint32_t t = 0;
    return mac_ipc_type(name, &t) == KR_OK ? t : 0xffffffffu;
}

static uint32_t recv_port(void)
{
    uint32_t n = 0;
    return mac_ipc_allocate(MAC_RIGHT_RECEIVE, &n) == KR_OK ? n : 0;
}

static void status_of(uint32_t name, mac_port_status *s)
{
    uint32_t info[17] = { 0 }, cnt = 10;
    memset(s, 0xee, sizeof *s);
    if (mac_ipc_get_attributes(name, 2, info, &cnt) == KR_OK)
        memcpy(s, info, sizeof *s);
}

TEST(a_new_task_holds_its_kernel_ports_under_the_macs_names)
{
    mac_ipc_reset();
    CHECK_EQ(type_of(MAC_NAME_TASK), T_SEND);
    CHECK_EQ(type_of(MAC_NAME_THREAD), T_SEND);
    CHECK_EQ(type_of(MAC_NAME_HOST), T_SEND);
    CHECK_EQ(mac_ipc_kobject(MAC_NAME_TASK, NULL), MAC_KO_TASK);
    CHECK_EQ(mac_ipc_kobject(MAC_NAME_THREAD, NULL), MAC_KO_THREAD);
    CHECK_EQ(mac_ipc_kobject(MAC_NAME_HOST, NULL), MAC_KO_HOST);
    uint64_t a[8] = { 0 };
    CHECK_EQ(mac_t_task_self(NULL, a), MAC_NAME_TASK);
    CHECK_EQ(mac_t_thread_self(NULL, a), MAC_NAME_THREAD);
    CHECK_EQ(mac_t_host_self(NULL, a), MAC_NAME_HOST);
    CHECK_EQ(urefs(MAC_NAME_TASK, MAC_RIGHT_SEND), 2u);
    CHECK_EQ(urefs(MAC_NAME_HOST, MAC_RIGHT_SEND), 2u);
    CHECK_EQ(mac_ipc_mod_refs(MAC_NAME_TASK, MAC_RIGHT_SEND, -1), KR_OK);
    CHECK_EQ(mac_ipc_deallocate(MAC_NAME_TASK), KR_INVALID_CAPABILITY);
    CHECK_EQ(type_of(MAC_NAME_TASK), T_SEND);
}

TEST(send_rights_count_user_references_as_the_mac_does)
{
    mac_ipc_reset();
    uint32_t n = recv_port();
    CHECK(n != 0);
    CHECK_EQ(type_of(n), T_RECV);
    CHECK_EQ(urefs(n, MAC_RIGHT_RECEIVE), 1u);
    CHECK_EQ(urefs(n, MAC_RIGHT_SEND), 0u);
    CHECK_EQ(mac_ipc_insert_right(n, n, MAC_MSGT_MAKE_SEND), KR_OK);
    CHECK_EQ(type_of(n), T_SEND_RECV);
    CHECK_EQ(urefs(n, MAC_RIGHT_SEND), 1u);
    CHECK_EQ(mac_ipc_insert_right(n, n, MAC_MSGT_MAKE_SEND), KR_OK);
    CHECK_EQ(mac_ipc_insert_right(n, n, MAC_MSGT_COPY_SEND), KR_OK);
    CHECK_EQ(urefs(n, MAC_RIGHT_SEND), 3u);
    CHECK_EQ(mac_ipc_insert_right(n, n, MAC_MSGT_MOVE_SEND), KR_OK);
    CHECK_EQ(urefs(n, MAC_RIGHT_SEND), 3u);
    CHECK_EQ(mac_ipc_mod_refs(n, MAC_RIGHT_SEND, 5), KR_OK);
    CHECK_EQ(urefs(n, MAC_RIGHT_SEND), 8u);
    CHECK_EQ(mac_ipc_deallocate(n), KR_OK);
    CHECK_EQ(urefs(n, MAC_RIGHT_SEND), 7u);
    CHECK_EQ(mac_ipc_mod_refs(n, MAC_RIGHT_SEND, -7), KR_OK);
    CHECK_EQ(type_of(n), T_RECV);
    CHECK_EQ(mac_ipc_mod_refs(n, MAC_RIGHT_SEND, 0), KR_INVALID_RIGHT);
    CHECK_EQ(mac_ipc_mod_refs(n, MAC_RIGHT_RECEIVE, 0), KR_OK);
    CHECK_EQ(mac_ipc_mod_refs(n, MAC_RIGHT_SEND, 0x10000), KR_INVALID_RIGHT);
    CHECK_EQ(mac_ipc_insert_right(n, n, MAC_MSGT_MAKE_SEND), KR_OK);
    CHECK_EQ(mac_ipc_mod_refs(n, MAC_RIGHT_SEND, 0x10000), KR_INVALID_VALUE);
    CHECK_EQ(mac_ipc_mod_refs(n, MAC_RIGHT_SEND, 0xfffd), KR_OK);
    CHECK_EQ(urefs(n, MAC_RIGHT_SEND), 65534u);
    CHECK_EQ(mac_ipc_mod_refs(n, MAC_RIGHT_SEND, 5), KR_OK);
    CHECK_EQ(urefs(n, MAC_RIGHT_SEND), 65535u);
    CHECK_EQ(mac_ipc_mod_refs(n, MAC_RIGHT_SEND, -1), KR_OK);
    CHECK_EQ(urefs(n, MAC_RIGHT_SEND), 65535u);
    CHECK_EQ(mac_ipc_mod_refs(n, MAC_RIGHT_SEND, -0xfffe), KR_OK);
    CHECK_EQ(urefs(n, MAC_RIGHT_SEND), 65535u);
    CHECK_EQ(mac_ipc_mod_refs(n, MAC_RIGHT_RECEIVE, -1), KR_OK);
    CHECK_EQ(type_of(n), T_DEAD);
    CHECK_EQ(urefs(n, MAC_RIGHT_DEAD_NAME), 65535u);
    CHECK_EQ(mac_ipc_mod_refs(n, MAC_RIGHT_SEND, -1), KR_INVALID_RIGHT);
    CHECK_EQ(mac_ipc_mod_refs(n, MAC_RIGHT_DEAD_NAME, 3), KR_OK);
    CHECK_EQ(mac_ipc_deallocate(n), KR_OK);
    CHECK_EQ(mac_ipc_mod_refs(n, MAC_RIGHT_DEAD_NAME, -4), KR_OK);
    CHECK_EQ(urefs(n, MAC_RIGHT_DEAD_NAME), 65535u);
}

TEST(dead_names_and_port_sets_come_and_go)
{
    mac_ipc_reset();
    uint32_t d = 0;
    CHECK_EQ(mac_ipc_allocate(MAC_RIGHT_DEAD_NAME, &d), KR_OK);
    CHECK_EQ(type_of(d), T_DEAD);
    CHECK_EQ(urefs(d, MAC_RIGHT_DEAD_NAME), 1u);
    CHECK_EQ(mac_ipc_mod_refs(d, MAC_RIGHT_DEAD_NAME, -1), KR_OK);
    CHECK_EQ(type_of(d), 0xffffffffu);
    CHECK_EQ(urefs(d, MAC_RIGHT_SEND), 0xffffffffu);
    uint32_t ps = 0, a = recv_port(), b = recv_port();
    CHECK_EQ(mac_ipc_allocate(MAC_RIGHT_PORT_SET, &ps), KR_OK);
    CHECK_EQ(type_of(ps), T_PSET);
    CHECK_EQ(urefs(ps, MAC_RIGHT_PORT_SET), 1u);
    CHECK_EQ(mac_ipc_move_member(a, ps), KR_OK);
    CHECK_EQ(mac_ipc_insert_member(b, ps), KR_OK);
    CHECK_EQ(mac_ipc_insert_member(b, ps), KR_ALREADY_IN_SET);
    mac_port_status s;
    status_of(a, &s);
    CHECK_EQ(s.pset, 1u);
    CHECK_EQ(mac_ipc_extract_member(a, ps), KR_OK);
    CHECK_EQ(mac_ipc_extract_member(a, ps), KR_NOT_IN_SET);
    CHECK_EQ(mac_ipc_move_member(b, 0), KR_OK);
    CHECK_EQ(mac_ipc_move_member(b, 0), KR_NOT_IN_SET);
    CHECK_EQ(mac_ipc_insert_member(a, ps), KR_OK);
    CHECK_EQ(mac_ipc_mod_refs(ps, MAC_RIGHT_PORT_SET, -1), KR_OK);
    CHECK_EQ(type_of(ps), 0xffffffffu);
    status_of(a, &s);
    CHECK_EQ(s.pset, 0u);
    CHECK_EQ(s.qlimit, 5u);
    CHECK_EQ(s.msgcount, 0u);
    CHECK_EQ(s.srights, 0u);
    CHECK_EQ(s.flags, 0u);
    uint32_t ps2 = 0;
    CHECK_EQ(mac_ipc_allocate(MAC_RIGHT_PORT_SET, &ps2), KR_OK);
    CHECK_EQ(mac_ipc_deallocate(ps2), KR_OK);
    CHECK_EQ(type_of(ps2), 0xffffffffu);
    uint32_t dn = 0;
    CHECK_EQ(mac_ipc_allocate(MAC_RIGHT_PORT_SET, &ps2), KR_OK);
    CHECK_EQ(mac_ipc_allocate(MAC_RIGHT_DEAD_NAME, &dn), KR_OK);
    CHECK_EQ(mac_ipc_move_member(a, b), KR_INVALID_RIGHT);
    CHECK_EQ(mac_ipc_move_member(dn, ps2), KR_INVALID_RIGHT);
    CHECK_EQ(mac_ipc_extract_member(b, ps2), KR_NOT_IN_SET);
}

TEST(construct_and_destruct_follow_their_options)
{
    mac_ipc_reset();
    uint8_t o[24] = { 0 };
    uint32_t flags = 0x10 | 0x01 | 0x02, q = 3, c = 0;
    memcpy(o, &flags, 4);
    memcpy(o + 4, &q, 4);
    CHECK_EQ(mac_ipc_construct(o, 0x99, &c), KR_OK);
    CHECK_EQ(type_of(c), T_SEND_RECV);
    CHECK_EQ(urefs(c, MAC_RIGHT_SEND), 1u);
    uint32_t info[17], cnt = 1;
    CHECK_EQ(mac_ipc_get_attributes(c, 1, info, &cnt), KR_OK);
    CHECK_EQ(cnt, 1u);
    CHECK_EQ(info[0], 3u);
    mac_port_status s;
    status_of(c, &s);
    CHECK_EQ(s.mscount, 1u);
    CHECK_EQ(s.srights, 1u);
    CHECK_EQ(s.flags, 2u);
    CHECK_EQ(s.qlimit, 3u);
    CHECK_EQ(mac_ipc_destruct(c, -1, 0x99), KR_OK);
    CHECK_EQ(type_of(c), 0xffffffffu);
    flags = 0x10;
    memcpy(o, &flags, 4);
    CHECK_EQ(mac_ipc_construct(o, 0, &c), KR_OK);
    CHECK_EQ(mac_ipc_insert_right(c, c, MAC_MSGT_MAKE_SEND), KR_OK);
    CHECK_EQ(mac_ipc_destruct(c, -1, 0), KR_OK);
    CHECK_EQ(type_of(c), T_DEAD);
    CHECK_EQ(urefs(c, MAC_RIGHT_DEAD_NAME), 1u);
    static const struct {
        uint32_t flags, q;
        int32_t kr;
    } bad[] = {
        { 0x80000000u, 0, KR_INVALID_ARGUMENT }, { 0x400, 0, KR_DENIED }, { 0x1c00, 0, KR_INVALID_ARGUMENT },
        { 0x02, 1025, KR_INVALID_VALUE },      { 0x1000, 0, KR_OK },     { 0x4400, 0, KR_OK },
        { 0x8000, 0, KR_OK },
    };
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) {
        memcpy(o, &bad[i].flags, 4);
        memcpy(o + 4, &bad[i].q, 4);
        CHECK_EQ(mac_ipc_construct(o, 0, &c), (uint32_t)bad[i].kr);
    }
    flags = 0x04 | 0x08;
    memcpy(o, &flags, 4);
    CHECK_EQ(mac_ipc_construct(o, 0, &c), KR_OK);
    status_of(c, &s);
    CHECK_EQ(s.flags, 9u);
    flags = 0x80 | 0x01;
    memcpy(o, &flags, 4);
    CHECK_EQ(mac_ipc_construct(o, 7, &c), KR_OK);
    status_of(c, &s);
    CHECK_EQ(s.flags, 0x42u);
}

TEST(guards_set_check_and_clear_as_the_mac_does)
{
    mac_ipc_reset();
    uint32_t g = recv_port();
    CHECK_EQ(mac_ipc_guard(g, 0xabc, 0), KR_OK);
    CHECK_EQ(mac_ipc_guard(g, 0xabc, 1), KR_INVALID_ARGUMENT);
    CHECK_EQ(mac_ipc_unguard(g, 0xabc), KR_OK);
    CHECK_EQ(mac_ipc_guard(g, 0xabd, 1), KR_OK);
    mac_port_status s;
    status_of(g, &s);
    CHECK_EQ(s.flags, 6u);
    CHECK_EQ(mac_ipc_unguard(g, 0xabd), KR_OK);
    uint32_t d = 0;
    CHECK_EQ(mac_ipc_allocate(MAC_RIGHT_DEAD_NAME, &d), KR_OK);
    CHECK_EQ(mac_ipc_guard(d, 1, 0), KR_INVALID_NAME);
    uint32_t sr = 0x44403;
    CHECK_EQ(mac_ipc_insert_right(sr, g, MAC_MSGT_MAKE_SEND_ONCE), KR_OK);
    CHECK_EQ(mac_ipc_guard(sr, 1, 0), KR_INVALID_RIGHT);
    CHECK_EQ(mac_ipc_guard(0x7ffff03, 1, 0), KR_INVALID_NAME);
    CHECK_EQ(mac_ipc_guard(0, 1, 0), KR_INVALID_NAME);
}

TEST(each_call_gives_the_macs_error)
{
    mac_ipc_reset();
    uint32_t n = recv_port();
    CHECK_EQ(mac_ipc_deallocate(n), KR_INVALID_RIGHT);
    CHECK_EQ(mac_ipc_deallocate(0x7ffff03), KR_INVALID_NAME);
    CHECK_EQ(mac_ipc_deallocate(0), KR_OK);
    CHECK_EQ(mac_ipc_deallocate(0xffffffffu), KR_OK);
    CHECK_EQ(mac_ipc_mod_refs(n, MAC_RIGHT_SEND, -1), KR_INVALID_RIGHT);
    CHECK_EQ(mac_ipc_mod_refs(n, MAC_RIGHT_SEND, 1), KR_INVALID_RIGHT);
    CHECK_EQ(mac_ipc_mod_refs(n, MAC_RIGHT_RECEIVE, -2), KR_INVALID_VALUE);
    CHECK_EQ(mac_ipc_mod_refs(n, MAC_RIGHT_RECEIVE, 1), KR_INVALID_VALUE);
    CHECK_EQ(mac_ipc_mod_refs(n, 10, 1), KR_INVALID_VALUE);
    CHECK_EQ(mac_ipc_mod_refs(0x7ffff03, MAC_RIGHT_SEND, 1), KR_INVALID_NAME);
    CHECK_EQ(mac_ipc_mod_refs(0x7ffff03, MAC_RIGHT_RECEIVE, -1), KR_INVALID_NAME);
    CHECK_EQ(mac_ipc_mod_refs(0, MAC_RIGHT_SEND, -1), KR_OK);
    CHECK_EQ(mac_ipc_mod_refs(0, MAC_RIGHT_RECEIVE, -1), KR_INVALID_NAME);
    CHECK_EQ(mac_ipc_mod_refs(0xffffffffu, MAC_RIGHT_SEND, -1), KR_OK);
    CHECK_EQ(mac_ipc_insert_right(n, n, MAC_MSGT_MAKE_SEND), KR_OK);
    CHECK_EQ(mac_ipc_mod_refs(n, MAC_RIGHT_SEND, -2), KR_INVALID_VALUE);
    uint32_t x = 0;
    CHECK_EQ(mac_ipc_allocate(MAC_RIGHT_SEND, &x), KR_INVALID_VALUE);
    CHECK_EQ(mac_ipc_allocate(7, &x), KR_INVALID_VALUE);
    uint32_t m = recv_port();
    CHECK_EQ(mac_ipc_destruct(m, -1, 0), KR_INVALID_RIGHT);
    CHECK_EQ(mac_ipc_destruct(n, 1, 0), KR_INVALID_VALUE);
    CHECK_EQ(mac_ipc_destruct(n, -2, 0), KR_INVALID_VALUE);
    CHECK_EQ(mac_ipc_insert_right(m + 0x100000, m, MAC_MSGT_MAKE_SEND), KR_RIGHT_EXISTS);
    CHECK_EQ(mac_ipc_insert_right(m, m, MAC_MSGT_MAKE_SEND_ONCE), KR_NAME_EXISTS);
    mac_port_status so;
    status_of(m, &so);
    CHECK_EQ(so.msgcount, 1u);
    CHECK_EQ(so.sorights, 1u);
    CHECK_EQ(so.seqno, 0u);
    CHECK_EQ(mac_ipc_insert_right(m, m, MAC_MSGT_COPY_SEND), KR_INVALID_RIGHT);
    CHECK_EQ(mac_ipc_insert_right(m, m, MAC_MSGT_MOVE_RECEIVE), KR_OK);
    CHECK_EQ(type_of(m), T_RECV);
    CHECK_EQ(mac_ipc_insert_right(m, m, 3), KR_INVALID_RIGHT);
    CHECK_EQ(mac_ipc_insert_right(m, 0xffffffffu, MAC_MSGT_COPY_SEND), KR_INVALID_NAME);
    CHECK_EQ(mac_ipc_insert_right(0, m, MAC_MSGT_MAKE_SEND), KR_INVALID_VALUE);
    CHECK_EQ(mac_ipc_insert_right(n + 0x200000, n, MAC_MSGT_COPY_SEND), KR_RIGHT_EXISTS);
    mac_port_status s;
    status_of(m, &s);
    CHECK_EQ(s.mscount, 1u);
    CHECK_EQ(s.srights, 0u);
    CHECK_EQ(mac_ipc_type(0, &x), KR_INVALID_NAME);
    CHECK_EQ(mac_ipc_type(0x7ffff03, &x), KR_INVALID_NAME);
    CHECK_EQ(type_of(0xffffffffu), T_DEAD);
    uint32_t info[17], cnt = 1;
    CHECK_EQ(mac_ipc_get_attributes(0x7ffff03, 1, info, &cnt), KR_INVALID_NAME);
    uint32_t d = 0;
    CHECK_EQ(mac_ipc_allocate(MAC_RIGHT_DEAD_NAME, &d), KR_OK);
    CHECK_EQ(mac_ipc_get_attributes(d, 1, info, &cnt), KR_INVALID_NAME);
    cnt = 17;
    CHECK_EQ(mac_ipc_get_attributes(m, 99, info, &cnt), KR_INVALID_ARGUMENT);
    cnt = 1;
    CHECK_EQ(mac_ipc_get_attributes(m, 2, info, &cnt), KR_FAILURE);
    cnt = 1;
    CHECK_EQ(mac_ipc_get_attributes(0, 1, info, &cnt), KR_OK);
    CHECK_EQ(cnt, 0u);
    cnt = 1;
    CHECK_EQ(mac_ipc_get_attributes(0, 3, info, &cnt), KR_OK);
    CHECK_EQ(cnt, 1u);
    CHECK_EQ(info[0], 0u);
    cnt = 17;
    CHECK_EQ(mac_ipc_get_attributes(m, 7, info, &cnt), KR_OK);
    CHECK_EQ(cnt, 17u);
    CHECK_EQ(info[3], 5u);
    cnt = 0;
    CHECK_EQ(mac_ipc_get_attributes(m, 9, info, &cnt), KR_INVALID_CAPABILITY);
    CHECK_EQ(urefs(MAC_NAME_TASK, MAC_RIGHT_SEND), 1u);
    CHECK_EQ(mac_ipc_deallocate(MAC_NAME_TASK), KR_INVALID_CAPABILITY);
    CHECK_EQ(mac_ipc_mod_refs(MAC_NAME_TASK, MAC_RIGHT_SEND, -1), KR_INVALID_CAPABILITY);
    CHECK_EQ(mac_ipc_destroy(MAC_NAME_TASK), KR_INVALID_CAPABILITY);
    CHECK_EQ(type_of(MAC_NAME_TASK), T_SEND);
}

TEST(named_allocation_and_destroy)
{
    mac_ipc_reset();
    CHECK_EQ(mac_ipc_allocate_name(MAC_RIGHT_RECEIVE, 0x77703), KR_OK);
    CHECK_EQ(type_of(0x77703), T_RECV);
    CHECK_EQ(mac_ipc_allocate_name(MAC_RIGHT_RECEIVE, 0x77703), KR_NAME_EXISTS);
    CHECK_EQ(mac_ipc_allocate_name(MAC_RIGHT_RECEIVE, 0x77707), KR_FAILURE);
    CHECK_EQ(type_of(0x77707), 0xffffffffu);
    CHECK_EQ(mac_ipc_allocate_name(MAC_RIGHT_RECEIVE, 0), KR_INVALID_VALUE);
    CHECK_EQ(mac_ipc_destroy(0x77703), KR_OK);
    CHECK_EQ(mac_ipc_destroy(0x77703), KR_INVALID_NAME);
    CHECK_EQ(mac_ipc_destroy(0), KR_OK);
    uint32_t r = mac_ipc_reply_port();
    CHECK(r != 0);
    CHECK_EQ(type_of(r), T_RECV);
    uint32_t s1 = mac_ipc_special_reply_port(), s2 = mac_ipc_special_reply_port();
    CHECK(s1 != 0 && s2 != 0 && s1 != s2);
    CHECK_EQ(type_of(s1), T_SEND_RECV);
    CHECK_EQ(urefs(s2, MAC_RIGHT_SEND), 1u);
    CHECK_EQ(mac_ipc_insert_right(s2, s2, MAC_MSGT_MAKE_SEND), KR_OK);
    CHECK_EQ(mac_ipc_insert_right(s2, s2, MAC_MSGT_COPY_SEND), KR_OK);
    CHECK_EQ(mac_ipc_deallocate(s2), KR_OK);
    CHECK_EQ(urefs(s2, MAC_RIGHT_SEND), 2u);
}

TEST(a_name_is_reused_with_a_new_generation)
{
    mac_ipc_reset();
    uint32_t a = recv_port();
    CHECK_EQ(mac_ipc_mod_refs(a, MAC_RIGHT_RECEIVE, -1), KR_OK);
    uint32_t b = recv_port();
    CHECK(b != a);
    CHECK_EQ(b >> 8, a >> 8);
    CHECK_EQ(type_of(a), 0xffffffffu);
    CHECK_EQ(mac_ipc_deallocate(a), KR_INVALID_NAME);
    CHECK_EQ(type_of(b), T_RECV);
}

TEST(a_destroyed_send_once_right_notifies_its_receiver)
{
    mac_ipc_reset();
    uint32_t n = recv_port(), so = 0x55503;
    CHECK_EQ(mac_ipc_insert_right(so, n, MAC_MSGT_MAKE_SEND_ONCE), KR_OK);
    CHECK_EQ(type_of(so), 0x40000u);
    mac_port_status s;
    status_of(n, &s);
    CHECK_EQ(s.sorights, 1u);
    CHECK_EQ(s.msgcount, 0u);
    CHECK_EQ(mac_ipc_deallocate(so), KR_OK);
    status_of(n, &s);
    CHECK_EQ(s.msgcount, 1u);
    CHECK_EQ(type_of(so), 0xffffffffu);
}

TEST(rights_to_a_destroyed_port_become_dead_names)
{
    mac_ipc_reset();
    uint32_t n = recv_port(), alias = 0x66603;
    CHECK_EQ(mac_ipc_insert_right(alias, n, MAC_MSGT_MAKE_SEND_ONCE), KR_OK);
    CHECK_EQ(mac_ipc_mod_refs(n, MAC_RIGHT_RECEIVE, -1), KR_OK);
    CHECK_EQ(type_of(alias), T_DEAD);
    CHECK_EQ(urefs(alias, MAC_RIGHT_DEAD_NAME), 1u);
    CHECK_EQ(mac_ipc_deallocate(alias), KR_OK);
    CHECK_EQ(type_of(alias), 0xffffffffu);
}

TEST(semaphores_are_kernel_ports_in_the_space)
{
    mac_ipc_reset();
    uint32_t s = mac_sem_create(1);
    CHECK(s != 0);
    CHECK_EQ(type_of(s), T_SEND);
    CHECK_EQ(mac_ipc_kobject(s, NULL), MAC_KO_SEMAPHORE);
    uint32_t r = recv_port();
    CHECK_EQ(mac_sem_signal(r, false), KR_INVALID_NAME);
    CHECK_EQ(mac_sem_destroy(s), KR_OK);
    CHECK_EQ(type_of(s), 0xffffffffu);
    CHECK_EQ(mac_sem_signal(s, false), KR_INVALID_NAME);
}

static uint64_t g_mem;

static uint64_t scratch(void)
{
    static const rl_guest_desc guest = { .name = "macos", .page_size = MAC_PAGE, .address_bits = 47, .tick_hz = 24000000 };
    if (!mac.vm.base && (rl_core_init(&guest, rl_arm64_cpu()) != 0 || rl_vm_init(&mac.vm, MAC_RESERVE_BITS, 0) != 0))
        return 0;
    if (!g_mem && rl_vm_set(&mac.vm, 0x240000000ull, MAC_PAGE, RL_VM_RW, 1, RL_VM_FRESH) == 0)
        g_mem = 0x240000000ull;
    return g_mem;
}

TEST(port_traps_check_their_target_and_guest_memory)
{
    mac_ipc_reset();
    uint64_t m = scratch();
    CHECK(m != 0);
    uint64_t a[8] = { MAC_NAME_TASK, MAC_RIGHT_RECEIVE, m, 0, 0, 0, 0, 0 };
    CHECK_EQ(mac_mach(NULL, NULL, 16, a), KR_OK);
    uint32_t n = 0;
    memcpy(&n, mac_host(m), 4);
    CHECK_EQ(type_of(n), T_RECV);
    a[2] = 8;
    CHECK_EQ(mac_mach(NULL, NULL, 16, a), KR_MEMORY_ERROR);
    a[0] = MAC_NAME_HOST;
    a[2] = m;
    CHECK_EQ(mac_mach(NULL, NULL, 16, a), MAC_SEND_INVALID_DEST);
    a[0] = 0;
    CHECK_EQ(mac_mach(NULL, NULL, 16, a), MAC_SEND_INVALID_DEST);
    a[0] = n;
    CHECK_EQ(mac_mach(NULL, NULL, 16, a), MAC_SEND_INVALID_DEST);
    uint64_t d[8] = { MAC_NAME_HOST, n };
    CHECK_EQ(mac_mach(NULL, NULL, 18, d), MAC_SEND_INVALID_DEST);
    uint64_t ir[8] = { MAC_NAME_TASK, n, n, MAC_MSGT_MAKE_SEND };
    CHECK_EQ(mac_mach(NULL, NULL, 21, ir), KR_OK);
    uint64_t mr[8] = { MAC_NAME_TASK, n, MAC_RIGHT_SEND, 4 };
    CHECK_EQ(mac_mach(NULL, NULL, 19, mr), KR_OK);
    CHECK_EQ(urefs(n, MAC_RIGHT_SEND), 5u);
    uint64_t dl[8] = { MAC_NAME_TASK, n };
    CHECK_EQ(mac_mach(NULL, NULL, 18, dl), KR_OK);
    CHECK_EQ(urefs(n, MAC_RIGHT_SEND), 4u);
    uint64_t ty[8] = { MAC_NAME_TASK, n, m + 8 };
    CHECK_EQ(mac_mach(NULL, NULL, 76, ty), KR_OK);
    uint32_t t = 0;
    memcpy(&t, mac_host(m + 8), 4);
    CHECK_EQ(t, T_SEND_RECV);
    ty[2] = 8;
    CHECK_EQ(mac_mach(NULL, NULL, 76, ty), KR_MEMORY_ERROR);
    uint32_t cnt = 40;
    memcpy(mac_host(m + 16), &cnt, 4);
    memset(mac_host(m + 32), 0xee, 80);
    uint64_t ga[8] = { MAC_NAME_TASK, n, 2, m + 32, m + 16 };
    CHECK_EQ(mac_mach(NULL, NULL, 40, ga), KR_OK);
    memcpy(&cnt, mac_host(m + 16), 4);
    CHECK_EQ(cnt, 10u);
    uint32_t w[11];
    memcpy(w, mac_host(m + 32), sizeof w);
    CHECK_EQ(w[3], 5u);
    CHECK_EQ(w[10], 0xeeeeeeeeu);
    ga[3] = 8;
    CHECK_EQ(mac_mach(NULL, NULL, 40, ga), KR_MEMORY_ERROR);
    ga[3] = m + 32;
    ga[4] = 8;
    CHECK_EQ(mac_mach(NULL, NULL, 40, ga), KR_MEMORY_ERROR);
    uint32_t opt[6] = { 0x10 | 0x01, 0, 0, 0, 0, 0 };
    memcpy(mac_host(m + 128), opt, sizeof opt);
    uint64_t co[8] = { MAC_NAME_TASK, m + 128, 0x55, m + 160 };
    CHECK_EQ(mac_mach(NULL, NULL, 24, co), KR_OK);
    uint32_t c = 0;
    memcpy(&c, mac_host(m + 160), 4);
    CHECK_EQ(type_of(c), T_SEND_RECV);
    co[1] = 8;
    CHECK_EQ(mac_mach(NULL, NULL, 24, co), KR_MEMORY_ERROR);
    co[1] = m + 128;
    co[3] = 8;
    CHECK_EQ(mac_mach(NULL, NULL, 24, co), KR_MEMORY_ERROR);
    uint64_t ds[8] = { MAC_NAME_TASK, c, (uint64_t)(int64_t)-1, 0x55 };
    CHECK_EQ(mac_mach(NULL, NULL, 25, ds), KR_OK);
    CHECK_EQ(type_of(c), 0xffffffffu);
    uint32_t ps = 0;
    CHECK_EQ(mac_ipc_allocate(MAC_RIGHT_PORT_SET, &ps), KR_OK);
    uint64_t im[8] = { MAC_NAME_TASK, n, ps };
    CHECK_EQ(mac_mach(NULL, NULL, 22, im), KR_OK);
    CHECK_EQ(mac_mach(NULL, NULL, 23, im), KR_OK);
    CHECK_EQ(mac_mach(NULL, NULL, 23, im), KR_NOT_IN_SET);
    CHECK_EQ(mac_mach(NULL, NULL, 20, im), KR_OK);
    uint64_t gd[8] = { MAC_NAME_TASK, n, 0x77, 0 };
    CHECK_EQ(mac_mach(NULL, NULL, 41, gd), KR_OK);
    CHECK_EQ(mac_mach(NULL, NULL, 42, gd), KR_OK);
    uint64_t none[8] = { 0 };
    uint32_t rp = (uint32_t)mac_mach(NULL, NULL, 26, none);
    CHECK_EQ(type_of(rp), T_RECV);
    uint32_t sp = (uint32_t)mac_mach(NULL, NULL, 50, none);
    CHECK_EQ(type_of(sp), T_SEND_RECV);
}

#ifndef _WIN32
typedef int (*scenario)(void);

static int exit_status(scenario f)
{
    fflush(stdout);
    pid_t p = fork();
    if (p == 0) {
        f();
        _exit(0);
    }
    int st = 0;
    waitpid(p, &st, 0);
    return st;
}

static int guarded_destroy(void)
{
    mac_ipc_reset();
    uint32_t n = recv_port();
    mac_ipc_guard(n, 0x1234, 0);
    return mac_ipc_mod_refs(n, MAC_RIGHT_RECEIVE, -1);
}

static int unguard_wrong(void)
{
    mac_ipc_reset();
    uint32_t n = recv_port();
    mac_ipc_guard(n, 0x1234, 0);
    return mac_ipc_unguard(n, 0x1235);
}

static int unguard_unguarded(void)
{
    mac_ipc_reset();
    return mac_ipc_unguard(recv_port(), 0);
}

static int destruct_wrong_guard(void)
{
    mac_ipc_reset();
    uint8_t o[24] = { 1 };
    uint32_t n = 0;
    mac_ipc_construct(o, 0x55, &n);
    return mac_ipc_destruct(n, 0, 0x56);
}

static int guard_twice(void)
{
    mac_ipc_reset();
    uint32_t n = recv_port();
    mac_ipc_guard(n, 0x1234, 0);
    return mac_ipc_guard(n, 0x1234, 0) == KR_INVALID_ARGUMENT ? 0 : 1;
}

TEST(guard_violations_end_the_process_with_sigkill_like_the_mac)
{
    static const scenario fatal[] = { guarded_destroy, unguard_wrong, unguard_unguarded, destruct_wrong_guard };
    for (unsigned i = 0; i < sizeof fatal / sizeof *fatal; i++) {
        int st = exit_status(fatal[i]);
        CHECK(WIFSIGNALED(st));
        CHECK_EQ(WTERMSIG(st), SIGKILL);
    }
    int st = exit_status(guard_twice);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 0);
}
#endif