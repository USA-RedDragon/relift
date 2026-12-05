#include <dlfcn.h>
#include <mach/mach.h>
#include <stdint.h>
#include <stdio.h>

/* What a second call of the two task-port routines libmalloc and libobjc make at start gives in a fresh process:
 * mach_vm_deferred_reclamation_buffer_allocate (4822) and task_restartable_ranges_register (8000). */
typedef kern_return_t alloc_fn(task_t, uint64_t *, uint64_t *, uint32_t, uint32_t);
typedef struct {
    uint64_t location;
    unsigned short length;
    unsigned short recovery_offs;
    unsigned int flags;
} range_t;
typedef kern_return_t reg_fn(task_t, range_t *, mach_msg_type_number_t);

int main(void)
{
    alloc_fn *a = (alloc_fn *)dlsym(RTLD_DEFAULT, "mach_vm_deferred_reclamation_buffer_allocate");
    reg_fn *r = (reg_fn *)dlsym(RTLD_DEFAULT, "task_restartable_ranges_register");
    printf("syms %d %d\n", a != NULL, r != NULL);
    if (a) {
        uint64_t addr = 0xdead, period = 0xdead;
        kern_return_t kr = a(mach_task_self(), &addr, &period, 0x3f8, 0x4003f8);
        printf("deferred_reclamation_buffer_allocate kr %d addr 0x%llx period 0x%llx\n", kr, (unsigned long long)addr,
               (unsigned long long)period);
    }
    if (r) {
        range_t rg = { (uint64_t)(uintptr_t)&main, 0x78, 0x78, 0 };
        kern_return_t kr = r(mach_task_self(), &rg, 1);
        printf("task_restartable_ranges_register kr %d\n", kr);
    }
    return 0;
}
