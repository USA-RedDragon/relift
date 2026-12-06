/**
 * @file proc.c
 * @brief proc_info, csrctl and crossarch_trap, as the Mac answers an ordinary process (runtime/tools/macos/sccap.py,
 * pidinfo.c: Apple M2, macOS 26.4.1).
 */
#include "mac_priv.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum {
    PROC_INFO_CALL_PIDINFO = 2,
    PROC_INFO_CALL_SET_DYLD_IMAGES = 0xf,
    PROC_PIDT_SHORTBSDINFO = 13,
    SHORTBSDINFO_SIZE = 64,
    SRUN = 2,
    PROC_FLAG_TRACED = 0x2,
    PROC_FLAG_LP64 = 0x10,
    PROC_FLAG_CONTROLT = 0x80,
    PROC_FLAG_EXEC = 0x4000,
    PROC_FLAG_IMPORTANCE_DONOR = 0x400000,
    CSR_SYSCALL_CHECK = 0,
    MAC_ESRCH = 3,
    MAC_EPERM = 1,
    MAC_EINVAL = 22,
    MAC_ENOTSUP = 45,
    MAC_ENOSYS = 78,
};

static uint64_t dyld_images;

/** @brief Field n (1-based) of /proc/self/stat, after the command name. */
static long long self_stat_field(int n)
{
    FILE *f = fopen("/proc/self/stat", "r");
    if (!f)
        return 0;
    char line[1024];
    char *ok = fgets(line, sizeof line, f);
    fclose(f);
    if (!ok)
        return 0;
    char *p = strrchr(line, ')');
    if (!p)
        return 0;
    p++;
    for (int i = 3; i <= n; i++) {
        while (*p == ' ')
            p++;
        if (i == n)
            return strtoll(p, NULL, 10);
        while (*p && *p != ' ')
            p++;
    }
    return 0;
}

static bool traced(void)
{
    FILE *f = fopen("/proc/self/status", "r");
    if (!f)
        return false;
    char line[256];
    long pid = 0;
    while (fgets(line, sizeof line, f))
        if (sscanf(line, "TracerPid: %ld", &pid) == 1)
            break;
    fclose(f);
    return pid != 0;
}

uint32_t mac_shortbsdinfo_flags(void)
{
    uint32_t f = PROC_FLAG_LP64 | PROC_FLAG_EXEC | PROC_FLAG_IMPORTANCE_DONOR;
    if (self_stat_field(7) != 0)
        f |= PROC_FLAG_CONTROLT;
    if (traced())
        f |= PROC_FLAG_TRACED;
    return f;
}

/** @brief struct proc_bsdshortinfo for this process: the host's ids, the executable's name as comm. */
static void shortbsdinfo(uint8_t out[SHORTBSDINFO_SIZE])
{
    memset(out, 0, SHORTBSDINFO_SIZE);
    uint32_t w[4] = { (uint32_t)getpid(), (uint32_t)getppid(), (uint32_t)getpgrp(), SRUN };
    memcpy(out, w, sizeof w);
    const char *path = mac.prog && mac.prog->exec_path ? mac.prog->exec_path : "";
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    size_t n = strlen(base);
    memcpy(out + 16, base, n < 15 ? n : 15);
    uid_t ruid, euid, suid;
    gid_t rgid, egid, sgid;
    getresuid(&ruid, &euid, &suid);
    getresgid(&rgid, &egid, &sgid);
    uint32_t t[8] = { mac_shortbsdinfo_flags(), euid, egid, ruid, rgid, suid, sgid, 0 };
    memcpy(out + 32, t, sizeof t);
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
        if (pid != getpid())
            return MAC_ESRCH;
        if (size < SHORTBSDINFO_SIZE)
            return MAC_EINVAL;
        uint8_t out[SHORTBSDINFO_SIZE];
        shortbsdinfo(out);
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
