/**
 * @file test_macos_x64.c
 * @brief The x86_64 Mac layer (RL_MAC_X64): the space of two far 64 GiB slots behind the address table, the commpage
 * an x86_64 process reads on the Mac (runtime/tools/macos/x86cap.c), and `syscall` by class: BSD calls with the
 * carry flag (close of a bad descriptor answers EBADF with the carry set, as on the Mac: ref x86page.txt), the
 * indirect call, Mach traps, the GS base call, and ENOSYS for a class the kernel does not have.
 */
#include "mac_priv.h"
#include "mach_ipc.h"
#include "runner.h"

#include <string.h>
#include <unistd.h>

static const rl_guest_desc x64_guest = {
    .name = "macos-x64-test",
    .page_size = MAC_PAGE,
    .address_bits = MAC_VA_BITS,
    .tick_hz = 1000000000,
};

static rl_ctx *g_ctx;

/** @brief A fresh x86_64 Mac space (slots 0 and 0x7ff), the commpage, the trap hook and a thread with a stack in g_ctx. */
static void make_space(void)
{
    rl_units_reset();
    memset(&mac, 0, sizeof mac);
    mac.heap_next = MAC_HEAP_LO;
    mac_ipc_reset();
    for (int i = 0; i < 3; i++) {
        mac.fds[i].used = true;
        mac.fds[i].host = i;
    }
    CHECK_EQ(rl_core_init(&x64_guest, rl_x64_cpu()), 0);
    static const uint16_t used[3] = { MAC_SLOT_LO, MAC_SLOT_NANO, MAC_SLOT_HI };
    CHECK_EQ(rl_vm_init_size(&mac.vm, 4ull << RL_SLOT_SHIFT, 0), 0);
    CHECK_EQ(rl_vm_slots_init(&mac.vm, used, 3), 0);
    rl_set_mem_base(mac.vm.base);
    mac_commpage();
    mac_x64_install();
    CHECK_EQ(rl_vm_set(&mac.vm, MAC_STACK_TOP - MAC_STACK_SIZE, MAC_STACK_SIZE, RL_VM_RW, 1, RL_VM_FRESH), 0);
    struct rl_thread *t = rl_thread_alloc();
    CHECK(t != NULL);
    g_ctx = t->ctx;
    g_ctx->r[RL_X64_RSP] = MAC_STACK_TOP - 0x100;
}

/** @brief Sets up a space in the calling test; it fails the test when that fails. */
#define SPACE()                                                                                                        \
    g_ctx = NULL;                                                                                                      \
    make_space();                                                                                                      \
    CHECK(g_ctx != NULL);                                                                                              \
    rl_ctx *c = g_ctx;                                                                                                 \
    (void)c

static void done(void)
{
    rl_thread_free(g_ctx->thread);
    rl_vm_destroy(&mac.vm);
    rl_units_reset();
}

static int sys(rl_ctx *c, uint64_t rax) { c->r[RL_X64_RAX] = rax; return rl_x64_trap(c, mac.vm.base, RL_X64_TRAP_SYSCALL); }

TEST(the_x86_64_commpage_is_the_macs_with_nanosecond_ticks)
{
    SPACE();
    char sig[16];
    rl_vm_kernel_read(&mac.vm, sig, MAC_COMMPAGE, 16);
    CHECK(memcmp(sig, "commpage 64-bit", 16) == 0);
    uint64_t caps = 0;
    uint16_t version = 0, line = 0;
    uint32_t scale = 0, shift = 0, gen = 0, family = 0;
    rl_vm_kernel_read(&mac.vm, &caps, MAC_COMMPAGE + 0x10, 8);
    rl_vm_kernel_read(&mac.vm, &version, MAC_COMMPAGE + 0x1e, 2);
    rl_vm_kernel_read(&mac.vm, &line, MAC_COMMPAGE + 0x26, 2);
    rl_vm_kernel_read(&mac.vm, &family, MAC_COMMPAGE + 0x40, 4);
    rl_vm_kernel_read(&mac.vm, &scale, MAC_COMMPAGE + 0x58, 4);
    rl_vm_kernel_read(&mac.vm, &shift, MAC_COMMPAGE + 0x5c, 4);
    rl_vm_kernel_read(&mac.vm, &gen, MAC_COMMPAGE + 0x68, 4);
    /* The Mac's machine bits, and only features the build says relift lifts (none in this test build). */
    CHECK_EQ(caps, 0x40000000000802a0ull);
    CHECK_EQ(caps & 0x1000, 0);
    uint32_t aes = 7;
    CHECK(mac_x86_feature_sysctl("hw.optional.aes", &aes));
    CHECK_EQ(aes, 0);
    CHECK(!mac_x86_feature_sysctl("hw.memsize", &aes));
    CHECK_EQ(version, 14);
    CHECK_EQ(line, 64);
    CHECK_EQ(family, 0x573b5eecu);
    /* ns = ((tsc - 0) << 1) * 2^31 >> 32 = tsc: one tick per nanosecond, as rl_x86_rdtsc counts. */
    CHECK_EQ(scale, 0x80000000u);
    CHECK_EQ(shift, 1u);
    CHECK_EQ(gen, 1u);
    /* Read-only to the guest, and in slot 0x7ff, far from slot 0. */
    CHECK(!rl_vm_host_writable(&mac.vm, MAC_COMMPAGE));
    CHECK(rl_vm_contains(&mac.vm, MAC_COMMPAGE, MAC_PAGE));
    CHECK(!mac_beyond_window(0x7ff800000000ull, MAC_PAGE));
    CHECK(!mac_beyond_window(0x100000000ull, MAC_PAGE));
    /* libmalloc's nano region maps where the Mac puts it. */
    CHECK(!mac_beyond_window(0x600000000000ull, 0x20000000ull));
    CHECK_EQ(mac_map_anon(0x600000000000ull, 0x20000000ull, 0, 0, 3), 0x600000000000ull);
    CHECK(mac_beyond_window(0x500000000000ull, MAC_PAGE));
    CHECK(mac_beyond_window(0xfffff000ull + (1ull << 36), MAC_PAGE));
    done();
}

TEST(mach_msg2_requires_readable_stack_arguments)
{
    SPACE();
    c->r[RL_X64_RSP] = 0;
    CHECK_EQ(sys(c, 0x100002f), RL_OK);
    CHECK_EQ(c->r[RL_X64_RAX], 1);
    done();
}

TEST(syscall_classes_reach_bsd_mach_and_machdep)
{
    SPACE();
    /* close(12345): EBADF with the carry set. */
    c->r[RL_X64_RDI] = 12345;
    CHECK_EQ(sys(c, 0x2000006), RL_OK);
    CHECK_EQ(c->r[RL_X64_RAX], 9);
    CHECK_EQ(c->cf, 1);
    /* getpid: this process, the carry clear. */
    c->cf = 1;
    CHECK_EQ(sys(c, 0x2000014), RL_OK);
    CHECK_EQ(c->r[RL_X64_RAX], (uint64_t)getpid());
    CHECK_EQ(c->cf, 0);
    /* The indirect call: syscall(SYS_close, 12345), its number in RDI and its arguments one register on. */
    c->r[RL_X64_RDI] = 6;
    c->r[RL_X64_RSI] = 12345;
    CHECK_EQ(sys(c, 0x2000000), RL_OK);
    CHECK_EQ(c->r[RL_X64_RAX], 9);
    CHECK_EQ(c->cf, 1);
    /* Mach traps by positive number: task_self_trap, mach_timebase_info (1/1 for x86_64). */
    CHECK_EQ(sys(c, 0x100001c), RL_OK);
    CHECK_EQ(c->r[RL_X64_RAX], MAC_NAME_TASK);
    uint64_t tb = MAC_STACK_TOP - 0x1000;
    c->r[RL_X64_RDI] = tb;
    CHECK_EQ(sys(c, 0x1000059), RL_OK);
    CHECK_EQ(c->r[RL_X64_RAX], 0);
    uint32_t nd[2] = { 0, 0 };
    rl_vm_kernel_read(&mac.vm, nd, tb, 8);
    CHECK_EQ(nd[0], 1u);
    CHECK_EQ(nd[1], 1u);
    /* thread_fast_set_cthread_self64 sets GS, where libpthread's TSD lives. */
    c->r[RL_X64_RDI] = 0x310004000ull;
    CHECK_EQ(sys(c, 0x3000003), RL_OK);
    CHECK_EQ(c->gs_base, 0x310004000ull);
    /* dyld's Rosetta trap number through the indirect call: ENOSYS, as an Intel Mac's xnu answers it. */
    c->r[RL_X64_RDI] = 0x7000004;
    c->cf = 0;
    CHECK_EQ(sys(c, 0x2000000), RL_OK);
    CHECK_EQ(c->r[RL_X64_RAX], 78);
    CHECK_EQ(c->cf, 1);
    /* The process is not translated. */
    const void *pv;
    uint32_t pn = 0;
    CHECK(mac_cpu_sysctl("sysctl.proc_translated", &pv, &pn));
    CHECK_EQ(pn, 4);
    CHECK_EQ(*(const uint32_t *)pv, 0);
    /* No class 7: ENOSYS with the carry set. */
    c->cf = 0;
    CHECK_EQ(sys(c, 0x7000001), RL_OK);
    CHECK_EQ(c->r[RL_X64_RAX], 78);
    CHECK_EQ(c->cf, 1);
    done();
}

TEST(a_mach_trap_allocates_in_slot_0_through_guest_memory)
{
    SPACE();
    /* _kernelrpc_mach_vm_allocate_trap reads and writes its address argument in guest memory. */
    uint64_t at = MAC_STACK_TOP - 0x2000, zero = 0;
    rl_vm_kernel_write(&mac.vm, at, &zero, 8);
    c->r[RL_X64_RDI] = MAC_NAME_TASK;
    c->r[RL_X64_RSI] = at;
    c->r[RL_X64_RDX] = 0x3000;
    c->r[RL_X64_R10] = 1;
    CHECK_EQ(sys(c, 0x100000a), RL_OK);
    CHECK_EQ(c->r[RL_X64_RAX], 0);
    uint64_t got = 0;
    rl_vm_kernel_read(&mac.vm, &got, at, 8);
    CHECK(got >= MAC_HEAP_LO && got < MAC_HEAP_HI);
    CHECK(rl_vm_contains(&mac.vm, got, 0x3000));
    done();
}

TEST(port_traps_take_their_arguments_from_the_x86_64_registers)
{
    SPACE();
    uint64_t at = MAC_STACK_TOP - 0x2000;
    c->r[RL_X64_RDI] = MAC_NAME_TASK;
    c->r[RL_X64_RSI] = MAC_RIGHT_RECEIVE;
    c->r[RL_X64_RDX] = at;
    CHECK_EQ(sys(c, 0x1000010), RL_OK);
    CHECK_EQ(c->r[RL_X64_RAX], 0);
    uint32_t n = 0;
    rl_vm_kernel_read(&mac.vm, &n, at, 4);
    c->r[RL_X64_RDI] = MAC_NAME_TASK;
    c->r[RL_X64_RSI] = n;
    c->r[RL_X64_RDX] = n;
    c->r[RL_X64_R10] = MAC_MSGT_MAKE_SEND;
    CHECK_EQ(sys(c, 0x1000015), RL_OK);
    CHECK_EQ(c->r[RL_X64_RAX], 0);
    c->r[RL_X64_RDI] = MAC_NAME_TASK;
    c->r[RL_X64_RSI] = n;
    c->r[RL_X64_RDX] = MAC_RIGHT_SEND;
    c->r[RL_X64_R10] = 2;
    CHECK_EQ(sys(c, 0x1000013), RL_OK);
    CHECK_EQ(c->r[RL_X64_RAX], 0);
    uint32_t refs = 0;
    CHECK_EQ(mac_ipc_get_refs(n, MAC_RIGHT_SEND, &refs), 0);
    CHECK_EQ(refs, 3u);
    c->r[RL_X64_RDI] = MAC_NAME_HOST;
    CHECK_EQ(sys(c, 0x1000012), RL_OK);
    CHECK_EQ(c->r[RL_X64_RAX], MAC_SEND_INVALID_DEST);
    done();
}

TEST(sgdt_and_sidt_read_as_on_the_mac)
{
    SPACE();
    rl_u128 g = rl_x64_desc(0), i = rl_x64_desc(1);
    CHECK_EQ((uint16_t)g, 0x97);
    CHECK_EQ((uint64_t)(g >> 16), UINT64_MAX);
    CHECK_EQ((uint16_t)i & 0xfff, 0);
    CHECK_EQ((uint64_t)(i >> 16), 0);
    done();
}

/** @brief Writes a 32-byte simple message to dest at at (copy-send, id 900, "legacy!!" as its body). */
static void legacy_msg(uint64_t at, uint32_t dest)
{
    uint32_t h[8] = { 0x13, 32, dest, 0, 0, 900, 0, 0 };
    memcpy(&h[6], "legacy!!", 8);
    rl_vm_kernel_write(&mac.vm, at, h, sizeof h);
}

TEST(mach_msg_traps_take_their_last_arguments_from_the_x86_64_stack)
{
    SPACE();
    uint32_t r = 0;
    CHECK_EQ(mac_ipc_allocate(MAC_RIGHT_RECEIVE, &r), 0);
    CHECK_EQ(mac_ipc_insert_right(r, r, MAC_MSGT_MAKE_SEND), 0);
    uint64_t buf = MAC_STACK_TOP - 0x3000, out = MAC_STACK_TOP - 0x2800, sp = c->r[RL_X64_RSP];
    uint64_t stack[2] = { 0, 0 };
    rl_vm_kernel_write(&mac.vm, sp + 8, stack, sizeof stack);
    legacy_msg(buf, r);
    c->r[RL_X64_RDI] = buf;
    c->r[RL_X64_RSI] = 3;
    c->r[RL_X64_RDX] = 32;
    c->r[RL_X64_R10] = 256;
    c->r[RL_X64_R8] = r;
    c->r[RL_X64_R9] = 0;
    CHECK_EQ(sys(c, 0x100001f), RL_OK);
    CHECK_EQ(c->r[RL_X64_RAX], 0);
    uint32_t got[10];
    rl_vm_kernel_read(&mac.vm, got, buf, sizeof got);
    uint32_t want[10] = { 0x1100, 32, 0, r, 0, 900, 0, 0, 0, 8 };
    memcpy(&want[6], "legacy!!", 8);
    CHECK_EQ(memcmp(got, want, sizeof want), 0);
    legacy_msg(buf, r);
    uint64_t ow[2] = { 0, out };
    rl_vm_kernel_write(&mac.vm, sp + 8, ow, sizeof ow);
    c->r[RL_X64_RSI] = 3;
    CHECK_EQ(sys(c, 0x1000020), RL_OK);
    CHECK_EQ(c->r[RL_X64_RAX], 0);
    rl_vm_kernel_read(&mac.vm, got, out, sizeof got);
    CHECK_EQ(memcmp(got, want, sizeof want), 0);
    uint32_t sent[8];
    rl_vm_kernel_read(&mac.vm, sent, buf, sizeof sent);
    CHECK_EQ(sent[5], 900u);
    CHECK_EQ(sent[0], 0x13u);
    c->r[RL_X64_RSI] = 0x102;
    c->r[RL_X64_RDX] = 0;
    c->r[RL_X64_R9] = 0;
    CHECK_EQ(sys(c, 0x100001f), RL_OK);
    CHECK_EQ(c->r[RL_X64_RAX], 0x10004003u);
    uint32_t n = 0, prev = 0x5a5a5a5a;
    CHECK_EQ(mac_ipc_allocate(MAC_RIGHT_RECEIVE, &n), 0);
    uint64_t pv = MAC_STACK_TOP - 0x2000;
    rl_vm_kernel_write(&mac.vm, pv, &prev, 4);
    rl_vm_kernel_write(&mac.vm, sp + 8, &pv, 8);
    c->r[RL_X64_RDI] = MAC_NAME_TASK;
    c->r[RL_X64_RSI] = r;
    c->r[RL_X64_RDX] = 72;
    c->r[RL_X64_R10] = 0;
    c->r[RL_X64_R8] = n;
    c->r[RL_X64_R9] = MAC_MSGT_MAKE_SEND_ONCE;
    CHECK_EQ(sys(c, 0x100004d), RL_OK);
    CHECK_EQ(c->r[RL_X64_RAX], 0);
    rl_vm_kernel_read(&mac.vm, &prev, pv, 4);
    CHECK_EQ(prev, 0u);
    done();
}
