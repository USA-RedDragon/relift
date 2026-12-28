#include <errno.h>
#include <sched.h>

int main(void)
{
    if (sched_yield() != 0)
        return 101;
    if (sched_getscheduler(0) != SCHED_OTHER)
        return 102;
    if (sched_getscheduler(-1) != -1 || errno != EINVAL)
        return 103;
    if (sched_get_priority_max(SCHED_OTHER) != 0)
        return 104;
    if (sched_get_priority_max(SCHED_FIFO) != 99)
        return 105;
    if (sched_get_priority_max(-1) != -1 || errno != EINVAL)
        return 106;
    if (sched_get_priority_min(SCHED_OTHER) != 0)
        return 107;
    if (sched_get_priority_min(SCHED_RR) != 1)
        return 108;
    if (sched_get_priority_min(-1) != -1 || errno != EINVAL)
        return 109;
    return 0;
}
