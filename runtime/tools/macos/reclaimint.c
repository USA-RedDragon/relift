#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* An interposer for the first mach_vm_deferred_reclamation_buffer_allocate libmalloc makes at process start: its
 * arguments, result and the mapped region, written to stderr. */
kern_return_t mach_vm_deferred_reclamation_buffer_allocate(task_t, uint64_t *, uint64_t *, uint32_t, uint32_t);

static kern_return_t my_alloc(task_t t, uint64_t *addr, uint64_t *period, uint32_t len, uint32_t max_len)
{
    kern_return_t kr = mach_vm_deferred_reclamation_buffer_allocate(t, addr, period, len, max_len);
    char buf[256];
    mach_vm_address_t a = *addr;
    mach_vm_size_t size = 0;
    vm_region_basic_info_data_64_t info;
    mach_msg_type_number_t n = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t obj;
    kern_return_t r = mach_vm_region(t, &a, &size, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&info, &n, &obj);
    int k = snprintf(buf, sizeof buf,
                     "reclaim_alloc len 0x%x max_len 0x%x kr 0x%x addr 0x%llx period 0x%llx region %d 0x%llx+0x%llx prot %d/%d\n",
                     len, max_len, kr, (unsigned long long)*addr, (unsigned long long)*period, r, (unsigned long long)a,
                     (unsigned long long)size, info.protection, info.max_protection);
    write(2, buf, (size_t)k);
    return kr;
}

__attribute__((used, section("__DATA,__interpose"))) static struct {
    const void *repl;
    const void *orig;
} g_interpose[] = { { (const void *)my_alloc, (const void *)mach_vm_deferred_reclamation_buffer_allocate } };
