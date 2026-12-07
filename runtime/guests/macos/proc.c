/**
 * @file proc.c
 * @brief proc_info, csrctl and crossarch_trap, as the Mac answers an ordinary process (runtime/tools/macos/sccap.py,
 * pidinfo.c: Apple M2, macOS 26.4.1).
 */
#include "mac_priv.h"

#include "mhost.h"

#include <string.h>

enum {
    PROC_INFO_CALL_PIDINFO = 2,
    PROC_INFO_CALL_SET_DYLD_IMAGES = 0xf,
    PROC_PIDT_SHORTBSDINFO = 13,
    SHORTBSDINFO_SIZE = 64,
    SRUN = 2,
    CSR_SYSCALL_CHECK = 0,
    MAC_ESRCH = 3,
    MAC_EPERM = 1,
    MAC_EINVAL = 22,
    MAC_ENOTSUP = 45,
    MAC_ENOSYS_PROC = 78,
    MAC_ENOSYS = 78,
};

static uint64_t dyld_images;

uint32_t mac_shortbsdinfo_flags(void)
{
    mh_identity id;
    return mh_ids(&id) == 0 ? id.flags : 0;
}

/** @brief struct proc_bsdshortinfo for this process (mhost.h's identity), the executable's name as comm. */
static int64_t shortbsdinfo(uint8_t out[SHORTBSDINFO_SIZE])
{
    mh_identity id;
    int64_t rc = mh_ids(&id);
    if (rc != 0)
        return rc;
    memset(out, 0, SHORTBSDINFO_SIZE);
    uint32_t w[4] = { id.pid, id.ppid, id.pgrp, SRUN };
    memcpy(out, w, sizeof w);
    const char *path = mac.prog && mac.prog->exec_path ? mac.prog->exec_path : "";
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    size_t n = strlen(base);
    memcpy(out + 16, base, n < 15 ? n : 15);
    uint32_t t[8] = { id.flags, id.euid, id.egid, id.ruid, id.rgid, id.suid, id.sgid, 0 };
    memcpy(out + 32, t, sizeof t);
    return 0;
}

int mac_proc_info(const uint64_t a[8], uint64_t r[2])
{
    uint32_t call = (uint32_t)a[0];
    int32_t pid = (int32_t)a[1];
    uint32_t flavor = (uint32_t)a[2];
    uint64_t buf = a[4], size = a[5];
    if (call == PROC_INFO_CALL_SET_DYLD_IMAGES) {
        dyld_images = buf;
        r[0] = 0;
        return 0;
    }
    if (call == PROC_INFO_CALL_PIDINFO && flavor == PROC_PIDT_SHORTBSDINFO) {
        if ((uint32_t)pid != mh_pid())
            return MAC_ESRCH;
        if (size < SHORTBSDINFO_SIZE)
            return MAC_EINVAL;
        uint8_t out[SHORTBSDINFO_SIZE];
        int64_t rc = shortbsdinfo(out);
        if (rc != 0)
            return (int)-rc;
        if (!rl_vm_contains(&mac.vm, buf, SHORTBSDINFO_SIZE))
            return 14;
        rl_vm_kernel_write(&mac.vm, buf, out, sizeof out);
        r[0] = SHORTBSDINFO_SIZE;
        return 0;
    }
    rl_report_unknown(0x50494e464f000000ull ^ ((uint64_t)call << 16) ^ flavor, "macos",
                      "proc_info call %u flavor %u is not answered (ENOSYS)", call, flavor);
    return MAC_ENOSYS;
}

uint64_t mac_dyld_images(void) { return dyld_images; }

int mac_csrctl(const uint64_t a[8])
{
    if ((uint32_t)a[0] == CSR_SYSCALL_CHECK)
        return MAC_EPERM;
    rl_report_unknown(0x4353520000000000ull ^ (uint32_t)a[0], "macos", "csrctl op %u is not answered (ENOSYS)",
                      (unsigned)a[0]);
    return MAC_ENOSYS;
}

int mac_crossarch_trap(void) { return MAC_ENOTSUP; }

/** @brief The thread's SA_ONSTACK flag as sigreturn's alternate-stack forms leave it. */
static _Thread_local bool g_on_alt_stack;

bool mac_on_alt_stack(void) { return g_on_alt_stack; }

int mac_sigreturn(const uint64_t a[8])
{
    uint32_t style = (uint32_t)a[1];
    if (style == MAC_UC_SET_ALT_STACK || style == MAC_UC_RESET_ALT_STACK) {
        g_on_alt_stack = style == MAC_UC_SET_ALT_STACK;
        return 0;
    }
    rl_report_unknown(0x5349475200000000ull | style, "macos",
                      "sigreturn from a signal frame (infostyle %u): relift delivers no signals yet (ENOSYS)", style);
    return MAC_ENOSYS_PROC;
}
