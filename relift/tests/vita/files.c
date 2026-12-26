#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <string.h>

static void listing(const char *dir)
{
    SceUID d = sceIoDopen(dir);
    if (d < 0) {
        sceClibPrintf("dopen %s: 0x%08X\n", dir, (unsigned)d);
        return;
    }
    SceIoDirent e;
    int files = 0, dirs = 0;
    while (sceIoDread(d, &e) > 0) {
        if (SCE_S_ISDIR(e.d_stat.st_mode))
            dirs++;
        else
            files++;
        sceClibPrintf("  %s %s %lld\n", SCE_S_ISDIR(e.d_stat.st_mode) ? "dir" : "file", e.d_name, e.d_stat.st_size);
    }
    sceClibPrintf("%s: %d files, %d dirs, dclose 0x%X\n", dir, files, dirs, (unsigned)sceIoDclose(d));
}

int main(void)
{
    char head[4] = { 0 };
    SceUID fd = sceIoOpen("app0:/eboot.bin", SCE_O_RDONLY, 0);
    int got = sceIoRead(fd, head, 4);
    SceOff end = sceIoLseek(fd, 0, SCE_SEEK_END);
    SceIoStat st;
    int sr = sceIoGetstatByFd(fd, &st);
    sceClibPrintf("app0 read %d %s, size matches %d, stat 0x%X %s\n", got, memcmp(head, "\177ELF", 4) ? "bad" : "ELF",
                  end == st.st_size, (unsigned)sr, SCE_S_ISREG(st.st_mode) ? "file" : "other");
    sceClibPrintf("app0 close 0x%X\n", (unsigned)sceIoClose(fd));
    sceClibPrintf("app0 write 0x%08X\n", (unsigned)sceIoOpen("app0:eboot.bin", SCE_O_WRONLY, 0));
    sceClibPrintf("app0 mkdir 0x%08X\n", (unsigned)sceIoMkdir("app0:new", 0777));
    sceClibPrintf("app0 missing 0x%08X\n", (unsigned)sceIoOpen("app0:missing.bin", SCE_O_RDONLY, 0));
    sceClibPrintf("escape 0x%08X\n", (unsigned)sceIoOpen("ux0:data/../../secret", SCE_O_RDONLY, 0));
    sceClibPrintf("mkdir 0x%X\n", (unsigned)sceIoMkdir("ux0:data/relift", 0777));
    sceClibPrintf("mkdir again 0x%08X\n", (unsigned)sceIoMkdir("ux0:data/relift", 0777));
    fd = sceIoOpen("ux0:data/relift/note.txt", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    sceClibPrintf("write %d\n", sceIoWrite(fd, "hello, files", 12));
    sceClibPrintf("read on write-only 0x%08X\n", (unsigned)sceIoRead(fd, head, 1));
    sceIoClose(fd);
    sceClibPrintf("closed twice 0x%08X\n", (unsigned)sceIoClose(fd));
    char text[32] = { 0 };
    fd = sceIoOpen("ux0:data/relift/./note.txt", SCE_O_RDONLY, 0);
    sceIoLseek32(fd, 7, SCE_SEEK_SET);
    got = sceIoRead(fd, text, sizeof text - 1);
    sceIoClose(fd);
    sceClibPrintf("read back %d \"%s\"\n", got, text);
    sr = sceIoGetstat("ux0:data/relift/note.txt", &st);
    sceClibPrintf("getstat 0x%X size %lld\n", (unsigned)sr, st.st_size);
    listing("ux0:data/relift");
    sceClibPrintf("rmdir full 0x%08X\n", (unsigned)sceIoRmdir("ux0:data/relift"));
    sceClibPrintf("remove 0x%X\n", (unsigned)sceIoRemove("ux0:data/relift/note.txt"));
    sceClibPrintf("remove again 0x%08X\n", (unsigned)sceIoRemove("ux0:data/relift/note.txt"));
    sceClibPrintf("rmdir 0x%X\n", (unsigned)sceIoRmdir("ux0:data/relift"));
    fd = sceIoOpen("savedata0:slot.bin", SCE_O_RDWR | SCE_O_CREAT, 0777);
    sceClibPrintf("save write %d\n", sceIoWrite(fd, "save", 4));
    sceClibPrintf("save close 0x%X\n", (unsigned)sceIoClose(fd));
    return 0;
}
