#include <stdint.h>
#include <stdio.h>
#define _O_WRONLY 1
#define _O_CREAT 0x100
#define _O_EXCL 0x400
#define _O_BINARY 0x8000
#define _O_NOINHERIT 0x80
#define _S_IREAD 0400
#define _S_IWRITE 0200
FILE *_wfopen(const wchar_t *, const wchar_t *);
int _wopen(const wchar_t *, int, ...);
int _wremove(const wchar_t *);
wchar_t *_wgetenv(const wchar_t *);
#define _fileno fileno
#define _fdopen fdopen
#define _close close
#define _get_osfhandle(fd) ((intptr_t)(fd))
