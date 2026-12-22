/** Restricted process view. VM operations bind their own receiver so callers cannot
 * obtain the mutable VM (and hence a second mutable guest base). */
#pragma once
#include "hos.h"

#define NVN_CFG_NATIVE_ORIGIN (hos.cfg.native_origin)
#define NVN_LOCK (hos.lock)
#define NVN_VM_ASLR_START (hos.lay.aslr_start)
#define NVN_VM_BASE ((const uint8_t *)hos.vm.base)
#define NVN_VM_CHANGE_HOOK (hos.vm.change_hook)
#define NVN_VM_CHANGES (hos.vm.changes)
#define NVN_VM_HOST_IMPORT_HOOK (hos.vm.host_import_hook)
#define NVN_VM_HOST_PAGE (hos.vm.host_page)
#define NVN_VM_LOCK (hos.vm.lock)
#define NVN_VM_MAP_GEN (hos.vm.map_gen)
#define NVN_VM_NATIVE_EXEC (hos.vm.native_exec)
#define NVN_VM_RELEASE_HOOK (hos.vm.release_hook)
#define NVN_VM_SIZE (hos.vm.size)
#define nvn_dirty_any(...) rl_dirty_any(&hos.vm, __VA_ARGS__)
#define nvn_dirty_mark_vm(...) rl_dirty_mark_vm(&hos.vm, __VA_ARGS__)
#define nvn_dirty_on() rl_dirty_on(&hos.vm)
#define nvn_dirty_take(...) rl_dirty_take(&hos.vm, __VA_ARGS__)
#define nvn_vm_changed_since_at(...) rl_vm_changed_since_at(&hos.vm, __VA_ARGS__)
#define nvn_vm_changes_since(...) rl_vm_changes_since(&hos.vm, __VA_ARGS__)
#define nvn_vm_contains(...) rl_vm_contains(&hos.vm, __VA_ARGS__)
#define nvn_vm_host_access(...) rl_vm_host_access(&hos.vm, __VA_ARGS__)
#define nvn_vm_host_prot(...) rl_vm_host_prot(&hos.vm, __VA_ARGS__)
#define nvn_vm_host_reapply(...) rl_vm_host_reapply(&hos.vm, __VA_ARGS__)
#define nvn_vm_host_watch(...) rl_vm_host_watch(&hos.vm, __VA_ARGS__)
#define nvn_vm_host_writable(...) rl_vm_host_writable(&hos.vm, __VA_ARGS__)
#define nvn_vm_kernel_read(...) rl_vm_kernel_read(&hos.vm, __VA_ARGS__)
#define nvn_vm_query(...) rl_vm_query(&hos.vm, __VA_ARGS__)
#define nvn_vm_region_changes_on() rl_vm_region_changes_on(&hos.vm)
#define nvn_vm_set(...) rl_vm_set(&hos.vm, __VA_ARGS__)

/** Guest destinations are VM-relative, never writable host pointers. Convert a read
 * view once, without subtracting unrelated C pointers. A foreign view stays invalid
 * even if a caller supplies a displacement that would wrap back into the VM. */
typedef struct nvn_guest_view {
    uint64_t offset;
} nvn_guest_view;

static inline nvn_guest_view nvn_guest(const uint8_t *view)
{
    uintptr_t p = (uintptr_t)view, base = (uintptr_t)NVN_VM_BASE;
    return (nvn_guest_view){ base && p >= base && p - base < NVN_VM_SIZE ? p - base : UINT64_MAX };
}

/** Validate both additions by subtraction before forming a pointer or notifying anyone. */
static inline bool nvn_guest_range(nvn_guest_view view, uint64_t displacement, uint64_t size, uint64_t *addr)
{
    uint64_t limit = NVN_VM_SIZE;
    if (!NVN_VM_BASE || !size || view.offset >= limit || displacement >= limit - view.offset)
        return false;
    *addr = view.offset + displacement;
    return size <= limit - *addr;
}

static inline bool nvn_guest_access(nvn_guest_view view, uint64_t offset, uint64_t size, uint32_t perm)
{
    uint64_t at;
    if (!nvn_guest_range(view, offset, size, &at))
        return false;
    uint64_t end = at + size;
    while (at < end) {
        rl_vm_block b = nvn_vm_query(at);
        if ((b.perm & perm) != perm || at < b.addr || at - b.addr >= b.size || b.addr + b.size <= at)
            return false;
        at = b.addr + b.size;
    }
    return true;
}
