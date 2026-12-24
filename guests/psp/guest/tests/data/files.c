/**
 * @file files.c
 * @brief relift's PSP file fixture (MIT, part of relift): reads a file of
 * the tree mounted as ms0:, seeks in it, lists its directory in name order,
 * reads its status, writes a new file through host0: and reads it back,
 * prints through sceIoWrite on stdout, and exits with status 5.
 */
#include <pspiofilemgr.h>
#include <pspkernel.h>
#include <pspstdio.h>

PSP_MODULE_INFO("relift_files", 0, 1, 0);

int sceKernelExitGameWithStatus(int status);

static SceUID out;

static unsigned len(const char *s)
{
    unsigned n = 0;
    while (s[n])
        n++;
    return n;
}

static void put(const char *s) { sceIoWrite(out, s, len(s)); }

static void put_hex(unsigned v)
{
    char b[12] = "0x";
    for (int i = 0; i < 8; i++)
        b[2 + i] = "0123456789abcdef"[(v >> (28 - 4 * i)) & 15u];
    b[10] = '\n';
    b[11] = 0;
    put(b);
}

static void line(const char *what, int v)
{
    put(what);
    put(" ");
    put_hex((unsigned)v);
}

int module_start(SceSize args, void *argp)
{
    (void)args;
    (void)argp;
    out = sceKernelStdout();
    char buf[64];
    SceUID fd = sceIoOpen("ms0:/data/hello.txt", PSP_O_RDONLY, 0);
    line("open", fd > 0);
    int n = sceIoRead(fd, buf, sizeof buf - 1);
    line("read", n);
    buf[n] = 0;
    put(buf);
    line("seek", (int)sceIoLseek(fd, 6, PSP_SEEK_SET));
    n = sceIoRead(fd, buf, 5);
    buf[n] = 0;
    put(buf);
    put("\n");
    line("seek end", (int)sceIoLseek32(fd, 0, PSP_SEEK_END));
    line("close", sceIoClose(fd));
    line("close again", sceIoClose(fd));
    line("missing", sceIoOpen("ms0:/data/missing.txt", PSP_O_RDONLY, 0));

    SceIoStat st;
    line("getstat", sceIoGetstat("umd0:/data/hello.txt", &st));
    line("size", (int)st.st_size);
    line("is a file", FIO_S_ISREG(st.st_mode));

    SceUID d = sceIoDopen("disc0:/data");
    line("dopen", d > 0);
    SceIoDirent e;
    for (;;) {
        for (unsigned i = 0; i < sizeof e; i++)
            ((char *)&e)[i] = 0;
        if (sceIoDread(d, &e) <= 0)
            break;
        if (e.d_name[0] == '.')
            continue;
        put("entry ");
        put(e.d_name);
        put(FIO_S_ISDIR(e.d_stat.st_mode) ? " dir\n" : " file\n");
    }
    line("dclose", sceIoDclose(d));

    fd = sceIoOpen("host0:/out.txt", PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    static const char msg[] = "written by the guest\n";
    line("write", sceIoWrite(fd, msg, sizeof msg - 1));
    sceIoClose(fd);
    fd = sceIoOpen("host0:/out.txt", PSP_O_RDONLY, 0);
    n = sceIoRead(fd, buf, sizeof buf - 1);
    buf[n] = 0;
    sceIoClose(fd);
    put(buf);
    line("remove", sceIoRemove("host0:/out.txt"));
    line("climb out", sceIoOpen("ms0:/../escape", PSP_O_RDONLY, 0));
    put("bye\n");
    sceKernelExitGameWithStatus(5);
    return 0;
}
