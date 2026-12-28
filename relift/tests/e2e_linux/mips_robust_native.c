#define _GNU_SOURCE
#include <linux/futex.h>
#include <stdio.h>
#include <sys/syscall.h>
#include <unistd.h>

int main(void)
{
    struct robust_list_head head = { .list.next = &head.list }, *saved, *readback;
    size_t size, got;
    if (syscall(SYS_get_robust_list, 0, &saved, &size) || syscall(SYS_set_robust_list, &head, sizeof head))
        return 1;
    long rc = syscall(SYS_get_robust_list, 0, &readback, &got);
    if (syscall(SYS_set_robust_list, saved, size) || rc || readback != &head || got != sizeof head)
        return 2;
    return putchar('Y') == 'Y' ? 0 : 3;
}
