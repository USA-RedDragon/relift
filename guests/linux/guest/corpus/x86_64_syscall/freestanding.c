/** The corpus's raw write without libc or a dynamic loader. */
#include "raw_write.h"

void _start(void)
{
    long written = raw_write();
    sc3(SYS_exit, written != 10, 0, 0);
    __builtin_unreachable();
}
