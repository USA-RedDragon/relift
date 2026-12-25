/**
 * @file mhost_m_linux.c
 * @brief The host counters host_statistics and host_processor_info report (mhost.h), on Linux and Android: load
 * averages from /proc/loadavg, per-CPU times from /proc/stat (USER_HZ, 100 on every Linux ABI relift runs on), and
 * memory from /proc/meminfo and /proc/vmstat. Android may refuse /proc/stat to an app; the call then fails and the
 * layer reports no ticks.
 */
#if defined(__linux__)

#include "mhost.h"

#include <stdio.h>
#include <string.h>

enum { D_EIO = 5 };

int64_t mh_load_avg(double out[3])
{
    FILE *f = fopen("/proc/loadavg", "r");
    if (!f)
        return -D_EIO;
    int n = fscanf(f, "%lf %lf %lf", &out[0], &out[1], &out[2]);
    fclose(f);
    return n == 3 ? 0 : -D_EIO;
}

int64_t mh_cpu_ticks(uint64_t *ticks, uint32_t max)
{
    FILE *f = fopen("/proc/stat", "r");
    if (!f)
        return -D_EIO;
    char line[512];
    int64_t n = 0;
    while (fgets(line, sizeof line, f)) {
        unsigned cpu;
        unsigned long long user, nice, sys, idle;
        if (strncmp(line, "cpu", 3) != 0 || line[3] < '0' || line[3] > '9')
            continue;
        if (sscanf(line, "cpu%u %llu %llu %llu %llu", &cpu, &user, &nice, &sys, &idle) != 5)
            continue;
        if ((uint64_t)n < max) {
            ticks[4 * n] = user;
            ticks[4 * n + 1] = sys;
            ticks[4 * n + 2] = idle;
            ticks[4 * n + 3] = nice;
        }
        n++;
    }
    fclose(f);
    return n ? n : -D_EIO;
}

int64_t mh_vm_stats(mh_vmstat *out)
{
    memset(out, 0, sizeof *out);
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f)
        return -D_EIO;
    char line[256];
    unsigned long long v, total = 0, free = 0, active = 0, inactive = 0, active_anon = 0, active_file = 0,
                          inactive_anon = 0, inactive_file = 0, unevictable = 0, slab = 0, stack = 0, tables = 0;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "MemTotal: %llu", &v) == 1)
            total = v;
        else if (sscanf(line, "MemFree: %llu", &v) == 1)
            free = v;
        else if (sscanf(line, "Active: %llu", &v) == 1)
            active = v;
        else if (sscanf(line, "Inactive: %llu", &v) == 1)
            inactive = v;
        else if (sscanf(line, "Active(anon): %llu", &v) == 1)
            active_anon = v;
        else if (sscanf(line, "Active(file): %llu", &v) == 1)
            active_file = v;
        else if (sscanf(line, "Inactive(anon): %llu", &v) == 1)
            inactive_anon = v;
        else if (sscanf(line, "Inactive(file): %llu", &v) == 1)
            inactive_file = v;
        else if (sscanf(line, "Unevictable: %llu", &v) == 1)
            unevictable = v;
        else if (sscanf(line, "Slab: %llu", &v) == 1)
            slab = v;
        else if (sscanf(line, "KernelStack: %llu", &v) == 1)
            stack = v;
        else if (sscanf(line, "PageTables: %llu", &v) == 1)
            tables = v;
    }
    fclose(f);
    if (!total)
        return -D_EIO;
    out->free = free * 1024;
    out->active = active * 1024;
    out->inactive = inactive * 1024;
    out->wired = (unevictable + slab + stack + tables) * 1024;
    out->external = (active_file + inactive_file) * 1024;
    out->internal = (active_anon + inactive_anon) * 1024;
    f = fopen("/proc/vmstat", "r");
    if (f) {
        char name[64];
        while (fscanf(f, "%63s %llu", name, &v) == 2) {
            if (!strcmp(name, "pgfault"))
                out->faults = v;
            else if (!strcmp(name, "pgpgin"))
                out->pageins = v;
            else if (!strcmp(name, "pgpgout"))
                out->pageouts = v;
            else if (!strcmp(name, "pswpin"))
                out->swapins = v;
            else if (!strcmp(name, "pswpout"))
                out->swapouts = v;
        }
        fclose(f);
    }
    return 0;
}

#endif
