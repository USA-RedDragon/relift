/* Compile the Darwin branches of the real writer against Linux libc. */
#define _GNU_SOURCE
#include "core.h"
#include <relift/settings.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#undef __linux__
#define __APPLE__ 1
#define RENAME_EXCL 0x04
#define F_FULLFSYNC 0x1234
#define renamex_np filesave_renamex_np
int renamex_np(const char *from, const char *to, unsigned flags);
#include "../../core/filesave.c"
