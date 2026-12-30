#include "orbis_int.h"
#include "hle_handlers.h"

#include <inttypes.h>
#include <stdio.h>

/** Native title measurements used type 11 for cached CPU writes and reads:
 * https://github.com/sainsaji/EVO-PLAYER-PS5/blob/3d7804bf9cd7b08857f9b75057950193ef70df48/docs/hardware/memory-budget.md
 * Native RADV uses type 12 with CPU/GPU access:
 * https://github.com/mihawk-99/PS5_Mesa/blob/25771336e69cad54f8d8a6dacdfa198fd00cf9a9/src/amd/vulkan/winsys/ps5/radv_ps5_platform.c
 * SharpProspero corroborates the listed cached (11) and cached shared (12) constants only:
 * https://github.com/SvenGDK/SharpProspero/blob/5dfdb4b0b166e83dc9ae275001afb695f12c7174/src/SharpProspero/Interop/Kernel/KernelMemory.cs#L18-L22
 * CPU backing is identical here; no GPU cache-coherency contract is implied.
 */
static uint32_t direct_type(rl_orbis_call *k, const char *name, unsigned index)
{
    uint32_t type = (uint32_t)k->a[index];
    if (type != RL_ORBIS_DIRECT_CACHED && type != RL_ORBIS_DIRECT_CACHED_SHARED)
        rl_orbis_stop_import_args(k->a, "orbis-memory", name, "unsupported memory type");
    return type;
}

/** PS5 zero alignment uses one guest page by inference, not a console measurement.
 * Kyty accepts zero for both PS4 allocators without rounding its free cursor:
 * https://github.com/InoriRus/Kyty/blob/4733b7e1c91b10554a52007903d74dc76c39a230/source/emulator/src/Kernel/Memory.cpp#L587-L647
 * shadPS4 models both through the same allocator and treats zero as alignment 1:
 * https://github.com/shadps4-emu/shadPS4/blob/cc8e0583ecf37cfe1f6c48934e055ba8bda1196c/src/core/libraries/kernel/memory.cpp#L76-L101
 * https://github.com/shadps4-emu/shadPS4/blob/cc8e0583ecf37cfe1f6c48934e055ba8bda1196c/src/core/kernel/dmem_map.cpp#L31-L50
 * Relift requires whole guest pages, so one page adds no size-based constraint.
 */
static uint64_t direct_allocation_alignment(uint64_t align)
{
    return !align && rl_orbis_ps5_space() ? RL_ORBIS_PAGE : align;
}

uint64_t h_sceKernelAllocateDirectMemory(rl_orbis_call *k)
{
    uint32_t type = direct_type(k, "sceKernelAllocateDirectMemory", 4);
    return rl_orbis_sce_error(rl_orbis_direct_allocate(k->a[0], k->a[1], k->a[2], direct_allocation_alignment(k->a[3]), type, k->a[5]));
}

/** PS5 13.60 wrapper admits the device protection bits and mapping flags:
 * https://github.com/orbkit-dev/orbdata/blob/4d899a8687592a2d0a50ca5fd6f002dfd1677b67/annotations/ps5/13.60/libkernel.yaml#L142
 * GPU read/write are 0x10/0x20; the next pair 0x40/0x80 is AMPR, not CPU access.
 * https://github.com/boykopovar/AnyPS5/pull/6825 records the permissions seen on retail 13.60.
 * https://github.com/LightningMods/etaHEN/blob/dafa13b562ddb137a4b4a97b9aaa287c0c57cc9c/Source%20Code/include/global.h#L24-L35 corroborates names/constants only.
 * This path does not implement GPU or AMPR permission enforcement.
 * Windows pagefile-backed shared sections charge commit up front; delayed commit needs a separate SEC_RESERVE design.
 */
uint64_t h_sceKernelMapDirectMemory(rl_orbis_call *k)
{
    uint32_t prot = (uint32_t)k->a[2], flags = (uint32_t)k->a[3];
    const uint32_t allowed = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE | RL_ORBIS_DEVICE_PROT;
    if (prot & ~allowed)
        rl_orbis_stop_import_args(k->a, "orbis-memory", "sceKernelMapDirectMemory", "unsupported protection");
    if (flags & ~(uint32_t)(RL_ORBIS_MAP_FIXED | RL_ORBIS_DIRECT_NO_OVERWRITE | RL_ORBIS_DIRECT_NO_COALESCE))
        rl_orbis_stop_import_args(k->a, "orbis-memory", "sceKernelMapDirectMemory", "unsupported flags");
    int rc = rl_orbis_direct_map(k->a[0], k->a[1], prot, flags, k->a[4], k->a[5]);
    if (rc == RL_ORBIS_FIXED_RANGE)
        rl_orbis_stop_import_args(k->a, "orbis-memory", "sceKernelMapDirectMemory", "address outside supported guest mapping range");
    if (rc == RL_ORBIS_DIRECT_HOST_PAGE)
        rl_orbis_stop_import_args(k->a, "orbis-memory", "sceKernelMapDirectMemory", "view exceeds host page granularity");
    if (rc == RL_ORBIS_EOPNOTSUPP)
        rl_orbis_stop_import_args(k->a, "orbis-memory", "sceKernelMapDirectMemory", "unsupported overlapping fixed view");
    if (rc == RL_ORBIS_EIO)
        rl_orbis_stop_import_args(k->a, "orbis-memory", "sceKernelMapDirectMemory", "could not publish or restore the view");
    return rl_orbis_sce_error(rc);
}

uint64_t h_sceKernelMapDirectMemory2(rl_orbis_call *k)
{
    uint64_t alignment;
    char detail[64];
    if (rl_orbis_import_stack_read(k, &alignment, sizeof alignment)) {
        const char *name = "sceKernelMapDirectMemory2";
        const uint32_t prot = (uint32_t)k->a[3], flags = (uint32_t)k->a[4];
        const bool measured = !alignment && k->a[1] == 0x10000 && (uint32_t)k->a[2] == RL_ORBIS_DIRECT_CACHED_SHARED &&
                              prot == (RL_ORBIS_PROT_GPU_READ | RL_ORBIS_PROT_GPU_WRITE) && flags == RL_ORBIS_MAP_FIXED;
        if (measured) {
            if (!rl_orbis_direct_map_gpu(k->a[0], k->a[5]))
                return 0;
        } else if (rl_orbis_ps5_space() && rl_orbis_local_control(name)) {
            const uint32_t allowed = RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE | RL_ORBIS_DEVICE_PROT;
            if (prot & ~allowed)
                rl_orbis_stop_import_args(k->a, "orbis-memory", name, "unsupported protection");
            if (flags & ~(uint32_t)(RL_ORBIS_MAP_FIXED | RL_ORBIS_DIRECT_NO_OVERWRITE | RL_ORBIS_DIRECT_NO_COALESCE))
                rl_orbis_stop_import_args(k->a, "orbis-memory", name, "unsupported flags");
            const int rc = rl_orbis_direct_map2_inferred(k->a[0], k->a[1], prot, flags, k->a[5], alignment);
            if (rc == RL_ORBIS_FIXED_RANGE || rc == RL_ORBIS_DIRECT_HOST_PAGE || rc == RL_ORBIS_EOPNOTSUPP || rc == RL_ORBIS_EIO)
                rl_orbis_stop_import_args(k->a, "orbis-memory", name, "could not publish inferred direct view");
            return rl_orbis_sce_error(rc);
        }
        snprintf(detail, sizeof detail, "alignment (stack)=0x%016" PRIx64, alignment);
    } else
        snprintf(detail, sizeof detail, "alignment (stack) unreadable");
    rl_orbis_stop_import_args_detail(k->a, "orbis-memory", "sceKernelMapDirectMemory2", "PS5 mapping contract is not verified", detail);
}

uint64_t h_sceKernelReleaseDirectMemory(rl_orbis_call *k)
{
    int rc = rl_orbis_direct_release(k->a[0], k->a[1]);
    if (rc == RL_ORBIS_EBUSY)
        rl_orbis_stop_import_args(k->a, "orbis-memory", "sceKernelReleaseDirectMemory", "allocation still has live views");
    if (rc == RL_ORBIS_EOPNOTSUPP)
        rl_orbis_stop_import_args(k->a, "orbis-memory", "sceKernelReleaseDirectMemory", "unsupported partial release");
    return rl_orbis_sce_error(rc);
}

static uint64_t direct_pool(rl_orbis_call *k, const char *name)
{
    uint64_t size = rl_orbis_direct_pool();
    if (!size)
        rl_orbis_stop_import_args(k->a, "orbis-memory", name, "no verified base PS5 pool size: missing native title memory parameters");
    if (rl_orbis_mmap_lo() >= rl_orbis_stub_base() || size > rl_orbis_stub_base() - rl_orbis_mmap_lo())
        rl_orbis_stop_import_args(k->a, "orbis-memory", name, "configured direct pool does not fit the guest virtual arena");
    return size;
}

uint64_t h_sceKernelGetDirectMemorySize(rl_orbis_call *k)
{
    return direct_pool(k, "sceKernelGetDirectMemorySize");
}

uint64_t h_sceKernelAllocateMainDirectMemory(rl_orbis_call *k)
{
    const char *name = "sceKernelAllocateMainDirectMemory";
    uint64_t size = direct_pool(k, name);
    uint32_t type = direct_type(k, name, 2);
    return rl_orbis_sce_error(rl_orbis_direct_allocate(0, size, k->a[0], direct_allocation_alignment(k->a[1]), type, k->a[3]));
}
