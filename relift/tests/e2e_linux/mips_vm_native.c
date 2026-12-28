#define _GNU_SOURCE
#include <stdio.h>
#include <sys/uio.h>
#include <unistd.h>

int main(void)
{
    int src = 124, dst = 0, copy = 0;
    struct iovec local = { &src, sizeof src }, remote = { &dst, sizeof dst };
    if (process_vm_writev(getpid(), &local, 1, &remote, 1, 0) != 4 || dst != src)
        return 1;
    local.iov_base = &copy;
    if (process_vm_readv(getpid(), &local, 1, &remote, 1, 0) != 4 || copy != src)
        return 2;
    return putchar('Y') == 'Y' ? 0 : 3;
}
