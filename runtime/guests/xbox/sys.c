/**
 * @file sys.c
 * @brief What a title's ring-0 instructions reach on the Xbox: CPUID answered
 * as the console's Pentium III, port I/O through a small device dispatcher
 * (PCI configuration, the PIC and PIT as no-ops, the SMBus controller over the
 * SMBus model of hal.c), MSRs stored and read back, the control and
 * descriptor-table registers stored, INVLPG a no-op, HLT a yield to the
 * scheduler, and segment loads that keep FS on the thread's KPCR.
 *
 * Facts: the Intel SDM vol. 2A (CPUID: feature bits, and "the data for the
 * highest basic information leaf is returned" above the maximum leaf); Intel
 * AP-485 (cache descriptors 0x01, 0x02, 0x03, 0x04, 0x08, 0x0C, 0x41); the
 * xboxdevwiki PCI and SMBus pages and xemu's hw/xbox (device ids, the
 * controller at 0xC000).
 */
#include "xbox_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @brief CPUID leaf 1 EAX: family 6, model 8 (Coppermine), stepping 0xA. */
#define P3_SIGNATURE 0x0000068Au
/**
 * @brief CPUID leaf 1 EDX: FPU VME DE PSE TSC MSR PAE MCE CX8 SEP MTRR PGE MCA
 * CMOV PAT PSE36 MMX FXSR SSE, nothing later.
 */
#define P3_EDX 0x0383F9FFu
/** @brief CPUID leaf 2 of a 128 KiB L2 Coppermine (AP-485 descriptors: 01 02 03 TLBs, 08 16K L1I, 04 TLB, 0C 16K L1D, 41 128K L2). */
static const uint32_t p3_leaf2[4] = {0x03020101u, 0, 0, 0x0C040841u};

static uint32_t p3_basic(uint32_t leaf, unsigned reg)
{
    if (leaf == 0) {
        static const uint32_t v[4] = {2u, 0x756e6547u, 0x6c65746eu, 0x49656e69u};
        return v[reg];
    }
    if (leaf == 1) {
        static const uint32_t v[4] = {P3_SIGNATURE, 0, 0, P3_EDX};
        return v[reg];
    }
    return p3_leaf2[reg];
}

static uint32_t p3_cpuid(uint32_t leaf, uint32_t sub, unsigned reg, uint32_t value)
{
    (void)sub;
    (void)value;
    if (reg >= 4)
        return 0;
    if (leaf == 0x80000000u)
        return reg == 0 ? 0x80000000u : 0;
    return p3_basic(leaf <= 2u ? leaf : 2u, reg);
}

static const struct {
    uint8_t bus, dev, fn;
    uint32_t id;
} pci_devices[] = {
    {0, 0, 0, 0x02A510DEu}, {0, 0, 3, 0x02A610DEu}, {0, 1, 0, 0x01B210DEu},  {0, 1, 1, 0x01B410DEu},
    {0, 2, 0, 0x01C210DEu}, {0, 3, 0, 0x01C210DEu}, {0, 4, 0, 0x01C310DEu},  {0, 5, 0, 0x01B010DEu},
    {0, 6, 0, 0x01B110DEu}, {0, 8, 0, 0x01B810DEu}, {0, 9, 0, 0x01BC10DEu},  {0, 30, 0, 0x01B710DEu},
    {1, 0, 0, 0x02A010DEu},
};

static uint32_t pci_config(uint32_t bus, uint32_t dev, uint32_t fn, uint32_t reg)
{
    for (size_t i = 0; i < sizeof pci_devices / sizeof pci_devices[0]; i++)
        if (pci_devices[i].bus == bus && pci_devices[i].dev == dev && pci_devices[i].fn == fn) {
            if (reg == 0)
                return pci_devices[i].id;
            if (reg == 0x10 && bus == 1)
                return RL_XBOX_NV2A;
            return 0;
        }
    return 0xFFFFFFFFu;
}

static uint32_t pci_read(const rl_xbox *m)
{
    uint32_t a = m->pci_addr;
    if (!(a & 0x80000000u))
        return 0xFFFFFFFFu;
    return pci_config((a >> 16) & 0xFFu, (a >> 11) & 31u, (a >> 8) & 7u, a & 0xFCu);
}

int xb_pci_space(xb_call *k)
{
    uint32_t bus = xb_arg(k, 0), slot = xb_arg(k, 1), reg = xb_arg(k, 2), buf = xb_arg(k, 3), len = xb_arg(k, 4);
    bool write = (xb_arg(k, 5) & 0xFFu) != 0;
    if (write) {
        if (len && !k->m->pci_space_write_logged) {
            k->m->pci_space_write_logged = true;
            fprintf(stderr, "xbox: HalReadWritePCISpace write to bus %u slot 0x%x register 0x%x (%u bytes) is not emulated\n",
                    bus, slot, reg, len);
        }
        return RL_OK;
    }
    for (uint32_t i = 0; i < len; i++) {
        uint32_t r = reg + i;
        uint32_t v = r < 256u ? pci_config(bus, slot & 31u, (slot >> 5) & 7u, r & 0xFCu) : 0xFFFFFFFFu;
        rl_st8(k->mem, buf + i, (uint8_t)(v >> (8u * (r & 3u))));
    }
    return RL_OK;
}

static void log_port(rl_xbox *m, uint16_t port, const char *what, uint32_t v)
{
    uint32_t bit = port & 0xFFFFu;
    if (m->port_seen[bit >> 3] & (1u << (bit & 7u)))
        return;
    m->port_seen[bit >> 3] |= (uint8_t)(1u << (bit & 7u));
    fprintf(stderr, "xbox: %s port 0x%04x (0x%x), no device behind it yet\n", what, port, v);
}

static bool is_quiet(uint16_t port)
{
    return port == 0x20 || port == 0x21 || port == 0xA0 || port == 0xA1 || (port >= 0x40 && port <= 0x43) ||
           port == 0x61 || port == 0x80;
}

enum { SMB_STATUS = 0, SMB_CONTROL = 2, SMB_ADDRESS = 4, SMB_DATA = 6, SMB_COMMAND = 8 };

static void smbus_start(rl_xbox *m)
{
    uint8_t ctl = m->smb[SMB_CONTROL];
    bool word = (ctl & 7u) == 3u, read = m->smb[SMB_ADDRESS] & 1u;
    uint8_t addr = (uint8_t)(m->smb[SMB_ADDRESS] >> 1), cmd = m->smb[SMB_COMMAND];
    uint32_t lo = m->smb[SMB_DATA], hi = m->smb[SMB_DATA + 1];
    int rc = xb_smbus_byte(m, addr, cmd, !read, &lo);
    if (rc == 0 && word)
        rc = xb_smbus_byte(m, addr, (uint8_t)(cmd + 1u), !read, &hi);
    if (read) {
        m->smb[SMB_DATA] = (uint8_t)lo;
        m->smb[SMB_DATA + 1] = (uint8_t)hi;
    }
    m->smb[SMB_STATUS] = rc == 0 ? 0x10u : 0x02u;
}

static uint32_t port_in(rl_ctx *c, uint16_t port, unsigned bits)
{
    rl_xbox *m = xb_m;
    uint32_t mask = bits >= 32 ? 0xFFFFFFFFu : (1u << bits) - 1u;
    if (port >= 0xCF8 && port <= 0xCFB)
        return (m->pci_addr >> ((port - 0xCF8u) * 8u)) & mask;
    if (port >= 0xCFC && port <= 0xCFF)
        return (pci_read(m) >> ((port - 0xCFCu) * 8u)) & mask;
    if (port >= 0xC000 && port < 0xC010) {
        uint32_t v = 0;
        for (unsigned i = 0; i < bits / 8u && port - 0xC000u + i < 16u; i++)
            v |= (uint32_t)m->smb[port - 0xC000u + i] << (8u * i);
        return v;
    }
    if (is_quiet(port)) {
        log_port(m, port, "read of", 0);
        return 0;
    }
    rl_guest_fatal(c, "xbox", "port input from 0x%04x (%u bits): no device behind it", port, bits);
    return 0;
}

static void port_out(rl_ctx *c, uint16_t port, uint32_t value, unsigned bits)
{
    rl_xbox *m = xb_m;
    if (port >= 0xCF8 && port <= 0xCFB && bits == 32) {
        m->pci_addr = value;
        return;
    }
    if (port >= 0xCFC && port <= 0xCFF) {
        log_port(m, port, "PCI configuration write through", value);
        return;
    }
    if (port >= 0xC000 && port < 0xC010) {
        for (unsigned i = 0; i < bits / 8u && port - 0xC000u + i < 16u; i++) {
            unsigned r = port - 0xC000u + i;
            uint8_t b = (uint8_t)(value >> (8u * i));
            m->smb[r] = r == SMB_STATUS ? (uint8_t)(m->smb[r] & ~b) : b;
            if (r == SMB_CONTROL && (b & 0x08u))
                smbus_start(m);
        }
        return;
    }
    if (is_quiet(port)) {
        log_port(m, port, "write to", value);
        return;
    }
    rl_guest_fatal(c, "xbox", "port output 0x%x to 0x%04x (%u bits): no device behind it", value, port, bits);
}

static uint64_t rdmsr(rl_ctx *c, uint32_t msr)
{
    (void)c;
    rl_xbox *m = xb_m;
    for (size_t i = 0; i < m->msr_n; i++)
        if (m->msrs[i].id == msr)
            return m->msrs[i].value;
    if (msr == 0xFE)
        return 0x508u;
    return 0;
}

static void wrmsr(rl_ctx *c, uint32_t msr, uint64_t value)
{
    rl_xbox *m = xb_m;
    for (size_t i = 0; i < m->msr_n; i++)
        if (m->msrs[i].id == msr) {
            m->msrs[i].value = value;
            return;
        }
    if (m->msr_n == m->msr_cap) {
        size_t capacity = m->msr_cap ? m->msr_cap * 2u : 16u;
        xb_msr *grown = capacity >= m->msr_cap && capacity <= SIZE_MAX / sizeof *grown
                            ? realloc(m->msrs, capacity * sizeof *grown)
                            : NULL;
        if (!grown) {
            rl_guest_fatal(c, "xbox", "wrmsr 0x%x: no host memory for the MSR table", msr);
            return;
        }
        m->msrs = grown;
        m->msr_cap = capacity;
    }
    m->msrs[m->msr_n++] = (xb_msr){msr, value};
}

static uint64_t sys(rl_ctx *c, uint8_t *mem, unsigned op, uint64_t a, uint64_t b)
{
    (void)mem;
    rl_xbox *m = xb_m;
    switch (op) {
    case RL_X86_SYS_HLT:
        xb_halt(m);
        return 0;
    case RL_X86_SYS_READ_CR:
        if (a < 5 && a != 1)
            return m->cr[a];
        break;
    case RL_X86_SYS_WRITE_CR:
        if (a < 5 && a != 1) {
            m->cr[a] = (uint32_t)b;
            if (a == 0)
                m->cr[0] |= 0x80000001u;
            return 0;
        }
        break;
    case RL_X86_SYS_INVLPG:
        return 0;
    case RL_X86_SYS_READ_DT:
        if (a < 6)
            return m->dt[a];
        break;
    case RL_X86_SYS_WRITE_DT:
        if (a < 6) {
            m->dt[a] = (uint32_t)b;
            return 0;
        }
        break;
    case RL_X86_SYS_LOAD_SEL:
        if (a < 2) {
            m->dt[4 + a] = (uint32_t)b;
            return 0;
        }
        break;
    default:
        break;
    }
    rl_guest_fatal(c, "xbox", "system instruction %u (0x%llx, 0x%llx) is not served", op, (unsigned long long)a,
                   (unsigned long long)b);
    return 0;
}

uint32_t rl_x86_load_seg(rl_ctx *c, unsigned seg, uint16_t sel)
{
    return seg == 4 && sel ? c->fs_base : 0;
}

void xb_sys_install(rl_xbox *m)
{
    m->cr[0] = 0x80010033u;
    m->cr[4] = 0x00000610u;
    rl_x86_set_cpuid_hook(p3_cpuid);
    static const rl_x86_sys_hooks hooks = {
        .port_in = port_in, .port_out = port_out, .rdmsr = rdmsr, .wrmsr = wrmsr, .sys = sys};
    rl_x86_set_sys_hooks(&hooks);
}

void xb_sys_remove(void)
{
    rl_x86_set_cpuid_hook(NULL);
    rl_x86_set_sys_hooks(NULL);
}
