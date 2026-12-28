#include <fcntl.h>
#include <mqueue.h>
#include <stdio.h>
#include <unistd.h>

int main(void)
{
    char name[64];
    snprintf(name, sizeof name, "/rl-queue-%ld", (long)getpid());
    struct mq_attr attr = { .mq_maxmsg = 2, .mq_msgsize = 16 };
    mqd_t fd = mq_open(name, O_CREAT | O_EXCL | O_RDWR, 0600, &attr);
    if (fd == (mqd_t)-1 || mq_unlink(name))
        return 1;
    struct mq_attr nb = { .mq_flags = O_NONBLOCK }, old;
    if (mq_notify(fd, NULL) || mq_setattr(fd, &nb, &old) || old.mq_flags ||
        mq_setattr(fd, &attr, &old) || old.mq_flags != O_NONBLOCK || mq_close(fd))
        return 2;
    return putchar('Y') == 'Y' ? 0 : 3;
}
