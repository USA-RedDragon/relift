#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <stdio.h>
#include <sys/mman.h>

static void show(const char *what, mach_vm_address_t at)
{
    mach_vm_size_t size;
    mach_port_t object;
    vm_region_basic_info_data_64_t b;
    vm_region_extended_info_data_t e;
    mach_msg_type_number_t n = VM_REGION_BASIC_INFO_COUNT_64;
    mach_vm_address_t q = at;
    kern_return_t kr = mach_vm_region(mach_task_self(), &q, &size, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&b, &n, &object);
    n = VM_REGION_EXTENDED_INFO_COUNT;
    mach_vm_address_t q2 = at;
    mach_vm_region(mach_task_self(), &q2, &size, VM_REGION_EXTENDED_INFO, (vm_region_info_t)&e, &n, &object);
    printf("%s kr=%d same=%d prot=%d max=%d inh=%d tag=%d\n", what, kr, q == at, b.protection, b.max_protection, b.inheritance,
           e.user_tag);
}

int main(void)
{
    mach_vm_address_t at = 0;
    mach_vm_size_t size = 0x40000;
    mach_vm_allocate(mach_task_self(), &at, size, VM_FLAGS_ANYWHERE | VM_MAKE_TAG(77));
    mach_vm_protect(mach_task_self(), at, size, 1, VM_PROT_READ | VM_PROT_WRITE);
    mach_vm_inherit(mach_task_self(), at, size, VM_INHERIT_SHARE);
    show("allocated", at);
    void *m = mmap((void *)at, size, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_ANON | MAP_PRIVATE, -1, 0);
    show("fixed mmap", at);
    printf("fixed at the address %d\n", m == (void *)at);
    void *t = mmap(0, 0x8000, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, VM_MAKE_TAG(240), 0);
    show("tagged mmap", (mach_vm_address_t)t);
    void *bad = mmap(0, 0x8000, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, VM_MAKE_TAG(241) | 0x12, 0);
    printf("extra flags refused %d\n", bad == MAP_FAILED);
    munmap((void *)at, size);
    show("after munmap", at);
    return 0;
}
