#include <stdio.h>
#include <string.h>
#include <wasi/api.h>

/* Standalone emcc's openat only knows stdio. Use the fixture's sole preopen. */
static FILE *open_preopened(const char *name, int writing)
{
    __wasi_fd_t fd;
    __wasi_oflags_t flags = writing ? __WASI_OFLAGS_CREAT | __WASI_OFLAGS_TRUNC : 0;
    __wasi_rights_t rights = writing ? __WASI_RIGHTS_FD_WRITE : __WASI_RIGHTS_FD_READ;
    if (__wasi_path_open(3, 0, name, strlen(name), flags, rights, 0, 0, &fd))
        return NULL;
    return fdopen(fd, writing ? "wb" : "rb");
}
