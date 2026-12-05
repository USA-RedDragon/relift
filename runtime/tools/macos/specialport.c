#include <mach/mach.h>
#include <stdio.h>

/* task_get_special_port for each special port of the task, as an ordinary process run from a shell sees it: the
 * kernel's return code and whether a port name comes back. */
int main(void)
{
    static const struct {
        int which;
        const char *name;
    } ports[] = {
        { TASK_KERNEL_PORT, "kernel" },   { TASK_HOST_PORT, "host" },           { TASK_NAME_PORT, "name" },
        { TASK_BOOTSTRAP_PORT, "bootstrap" }, { TASK_INSPECT_PORT, "inspect" }, { TASK_READ_PORT, "read" },
        { TASK_ACCESS_PORT, "access" },   { TASK_DEBUG_CONTROL_PORT, "debug" }, { TASK_RESOURCE_NOTIFY_PORT, "resource" },
    };
    for (unsigned i = 0; i < sizeof ports / sizeof *ports; i++) {
        mach_port_t p = MACH_PORT_NULL;
        kern_return_t kr = task_get_special_port(mach_task_self(), ports[i].which, &p);
        mach_port_type_t t = 0;
        if (p)
            mach_port_type(mach_task_self(), p, &t);
        printf("which %d (%s): kr 0x%x port %s type 0x%x\n", ports[i].which, ports[i].name, kr, p ? "set" : "null", t);
    }
    return 0;
}
