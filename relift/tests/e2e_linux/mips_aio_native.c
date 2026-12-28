#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/aio_abi.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

int main(void)
{
    aio_context_t ctx = 0;
    if (syscall(SYS_io_setup, 2, &ctx))
        return 1;
    int fd = open("/proc/self/exe", O_RDONLY);
    if (fd < 0)
        return 2;
    char buf[4];
    struct iocb cb = { .aio_data = 73, .aio_lio_opcode = IOCB_CMD_PREAD, .aio_fildes = fd,
                       .aio_buf = (uintptr_t)buf, .aio_nbytes = sizeof buf };
    struct iocb *vec[] = { &cb };
    if (syscall(SYS_io_submit, ctx, 1, vec) != 1)
        return 3;
    struct io_event ev;
    struct timespec ts = {0};
    if (syscall(SYS_io_getevents, ctx, 1, 1, &ev, &ts) != 1 || ev.obj != (uintptr_t)&cb ||
        ev.data != 73 || ev.res != 4 || memcmp(buf, "\177ELF", 4))
        return 4;
    if (syscall(SYS_io_cancel, ctx, &cb, &ev) != -1 || errno != EINVAL)
        return 5;
    if (syscall(SYS_io_pgetevents, ctx, 0, 1, &ev, &ts, NULL))
        return 6;
    if (close(fd) || syscall(SYS_io_destroy, ctx))
        return 7;
    return putchar('A') == 'A' ? 0 : 8;
}
