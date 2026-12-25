/**
 * @file mhost_m_darwin.c
 * @brief The host counters host_statistics and host_processor_info report (mhost.h), on macOS and iOS: the host is a
 * Mac, so they are its own host_statistics64, host_processor_info and getloadavg answers.
 */
#if defined(__APPLE__)

#include "mhost.h"

#include <mach/mach.h>
#include <stdlib.h>
#include <string.h>

enum { D_EIO = 5 };

int64_t mh_load_avg(double out[3]) { return getloadavg(out, 3) == 3 ? 0 : -D_EIO; }

int64_t mh_cpu_ticks(uint64_t *ticks, uint32_t max)
{
    natural_t n = 0;
    processor_info_array_t info = NULL;
    mach_msg_type_number_t cnt = 0;
    if (host_processor_info(mach_host_self(), PROCESSOR_CPU_LOAD_INFO, &n, &info, &cnt) != KERN_SUCCESS)
        return -D_EIO;
    for (natural_t i = 0; i < n && i < max; i++)
        for (int k = 0; k < 4; k++)
            ticks[4 * i + k] = (uint32_t)info[CPU_STATE_MAX * i + k];
    vm_deallocate(mach_task_self(), (vm_address_t)info, cnt * sizeof *info);
    return n;
}

int64_t mh_vm_stats(mh_vmstat *out)
{
    memset(out, 0, sizeof *out);
    vm_statistics64_data_t s;
    mach_msg_type_number_t cnt = HOST_VM_INFO64_COUNT;
    if (host_statistics64(mach_host_self(), HOST_VM_INFO64, (host_info64_t)&s, &cnt) != KERN_SUCCESS)
        return -D_EIO;
    uint64_t pg = vm_page_size;
    out->free = s.free_count * pg;
    out->active = s.active_count * pg;
    out->inactive = s.inactive_count * pg;
    out->wired = s.wire_count * pg;
    out->speculative = s.speculative_count * pg;
    out->purgeable = s.purgeable_count * pg;
    out->throttled = s.throttled_count * pg;
    out->external = s.external_page_count * pg;
    out->internal = s.internal_page_count * pg;
    out->compressor = s.compressor_page_count * pg;
    out->zero_fill = s.zero_fill_count;
    out->reactivations = s.reactivations;
    out->pageins = s.pageins;
    out->pageouts = s.pageouts;
    out->faults = s.faults;
    out->cow_faults = s.cow_faults;
    out->lookups = s.lookups;
    out->hits = s.hits;
    out->purges = s.purges;
    out->decompressions = s.decompressions;
    out->compressions = s.compressions;
    out->swapins = s.swapins;
    out->swapouts = s.swapouts;
    out->uncompressed = s.total_uncompressed_pages_in_compressor;
    out->swapped = s.swapped_count;
    return 0;
}

#endif
