#ifndef RELIFT_HOST_CODE_SWAP_H
#define RELIFT_HOST_CODE_SWAP_H

#include <stdint.h>
#include <sys/mman.h>
#if defined(__APPLE__)
#include <mach/mach.h>
#include <mach/mach_vm.h>
#endif

static inline int rl_host_code_swap(void *dst, void *snapshot, size_t len)
{
#if defined(__linux__)

    return mremap(snapshot, len, len, MREMAP_MAYMOVE | MREMAP_FIXED, dst) == dst;
#elif defined(__APPLE__)
    mach_vm_address_t target = (mach_vm_address_t)(uintptr_t)dst;
    vm_prot_t current, maximum;
    kern_return_t kr = mach_vm_remap(mach_task_self(), &target, len, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE,
                                     mach_task_self(), (mach_vm_address_t)(uintptr_t)snapshot, FALSE, &current,
                                     &maximum, VM_INHERIT_COPY);
    return kr == KERN_SUCCESS && target == (mach_vm_address_t)(uintptr_t)dst &&
           (current & (VM_PROT_WRITE | VM_PROT_EXECUTE)) == VM_PROT_EXECUTE && munmap(snapshot, len) == 0;
#else
    (void)dst;
    (void)snapshot;
    (void)len;
    return 0;
#endif
}

#endif
