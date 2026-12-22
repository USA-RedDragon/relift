/** @file test_wii_nand.c
 * Exercise the storage side of IOS in an isolated synthetic NAND. */
#include "runner.h"
#include "wii_nand.h"
#include "wii_settings.h"
#include <relift/settings.h>
#include <dirent.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/wait.h>

#define DATA "/title/00010000/41424345/data"
#define SLOT DATA "/slot"
static void cleanup(const char *path)
{
    DIR *dir = opendir(path);
    struct dirent *e;
    CHECK(dir);
    while ((e = readdir(dir))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        char file[512];
        struct stat st;
        snprintf(file, sizeof file, "%s/%s", path, e->d_name);
        CHECK_EQ(lstat(file, &st), 0);
        if (S_ISDIR(st.st_mode))
            cleanup(file);
        else
            CHECK_EQ(unlink(file), 0);
    }
    closedir(dir);
    CHECK_EQ(rmdir(path), 0);
}
static unsigned offset(const uint8_t *p)
{
    return 256u * p[0] + p[1];
}
TEST(wii_nand_console_settings)
{
    char root[PATH_MAX];
    CHECK(t_mkdtemp(root, sizeof root, "wii-options-XXXXXX"));
    rl_wii_declare_settings();
    CHECK_EQ(rl_settings_set("save.dir", root), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("system.language", "fr"), RL_SETTING_OK);
    CHECK_EQ(rl_settings_set("system.widescreen", "false"), RL_SETTING_OK);
    rl_wii_nand *n = rl_wii_nand_mount(NULL, 0x4142434a, false);
    CHECK(n);
    char host[128];
    snprintf(host, sizeof host, "%s/wii/shared2/sys/SYSCONF", root);
    FILE *file = fopen(host, "rb");
    CHECK(file);
    uint8_t sys[16384];
    CHECK_EQ(fread(sys, 1, sizeof sys, file), sizeof sys);
    fclose(file);
    CHECK_EQ(sys[offset(sys + offset(sys + 0x3fe4)) + 8], 3);
    CHECK_EQ(sys[offset(sys + offset(sys + 0x3ff8)) + 7], 0);
    unsigned rumble = offset(sys + offset(sys + 0x3fba)) + 7;
    int fd = rl_wii_nand_open(n, "/shared2/sys/SYSCONF", 3);
    CHECK(fd >= 0);
    CHECK_EQ(rl_wii_nand_seek(n, fd, (int32_t)rumble, 0), rumble);
    CHECK_EQ(rl_wii_nand_write(n, fd, "", 1), 1);
    rl_wii_nand_free(n);
    CHECK_EQ(rl_settings_set("system.widescreen", "true"), RL_SETTING_OK);
    n = rl_wii_nand_mount(NULL, 0x41424350, true);
    CHECK(n);
    fd = rl_wii_nand_open(n, "/shared2/sys/SYSCONF", 1);
    CHECK(fd >= 0);
    CHECK_EQ(rl_wii_nand_read(n, fd, sys, sizeof sys), sizeof sys);
    CHECK_EQ(sys[offset(sys + offset(sys + 0x3ff8)) + 7], 1);
    CHECK_EQ(sys[offset(sys + offset(sys + 0x3fee)) + 8], 1);
    CHECK_EQ(sys[rumble], 0);
    rl_wii_nand_free(n);
    cleanup(root);
}
TEST(wii_nand_save)
{
    char root[PATH_MAX];
    CHECK(t_mkdtemp(root, sizeof root, "wii-test-XXXXXX"));
    rl_wii_nand *n = rl_wii_nand_mount(root, 0x41424345, true);
    CHECK(n);
    int fd = rl_wii_nand_open(n, "/shared2/sys/SYSCONF", 1);
    CHECK(fd >= 0);
    uint32_t len, pos;
    CHECK_EQ(rl_wii_nand_stat(n, fd, &len, &pos), 0);
    CHECK_EQ(len, 16384);
    CHECK_EQ(rl_wii_nand_close(n, fd), 0);
    rl_wii_attr a = {.owner = 3, .group = 1, .attr = 8};
    CHECK_EQ(rl_wii_nand_create(n, "/tmp/slot", false, &a), 0);
    CHECK_EQ(rl_wii_nand_create(n, "/tmp/slot", false, &a), -105);
    fd = rl_wii_nand_open(n, "/tmp/slot", 3);
    CHECK(fd >= 0);
    CHECK_EQ(rl_wii_nand_write(n, fd, "hello", 5), 5);
    CHECK_EQ(rl_wii_nand_seek(n, fd, -4, 2), 1);
    CHECK_EQ(rl_wii_nand_write(n, fd, "a", 1), 1);
    CHECK_EQ(rl_wii_nand_close(n, fd), 0);
    CHECK_EQ(rl_wii_nand_rename(n, "/tmp/slot", SLOT), 0);
    rl_wii_nand_free(n);
    n = rl_wii_nand_mount(root, 0x41424345, true);
    CHECK(n);
    CHECK_EQ(rl_wii_nand_getattr(n, SLOT, &a), 0);
    CHECK_EQ(a.attr, 8);
    CHECK_EQ(a.group, 1);
    char names[13];
    uint32_t count = 1;
    CHECK_EQ(rl_wii_nand_list(n, DATA, names, &count), 0);
    CHECK_EQ(count, 1);
    CHECK(!strcmp(names, "slot"));
    CHECK_EQ(rl_wii_nand_usage(n, DATA, &len, &pos), 0);
    CHECK_EQ(len, 1);
    CHECK_EQ(pos, 2);
    fd = rl_wii_nand_open(n, SLOT, 3);
    CHECK(fd >= 0);
    pid_t child = fork();
    CHECK(child >= 0);
    if (!child) {
        struct rlimit limit = {2, 2};
        signal(SIGXFSZ, SIG_DFL);
        if (setrlimit(RLIMIT_FSIZE, &limit))
            _exit(1);
        rl_wii_nand_write(n, fd, "broken", 6);
        _exit(2);
    }
    int status;
    CHECK_EQ(waitpid(child, &status, 0), child);
    CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGXFSZ);
    CHECK_EQ(rl_wii_nand_read(n, fd, names, 13), 5);
    CHECK(!memcmp(names, "hallo", 5));
    CHECK_EQ(rl_wii_nand_close(n, fd), 0);
    a.owner = 1;
    CHECK_EQ(rl_wii_nand_setattr(n, SLOT, &a), 0);
    CHECK_EQ(rl_wii_nand_open(n, SLOT, 2), -102);
    CHECK(rl_wii_nand_delete(n, DATA "/../data/slot") < 0);
    rl_wii_nand *other = rl_wii_nand_mount(root, 0x42424345, true);
    CHECK(other);
    CHECK_EQ(rl_wii_nand_open(other, SLOT, 1), -102);
    CHECK_EQ(rl_wii_nand_delete(other, SLOT), -102);
    CHECK_EQ(rl_wii_nand_usage(other, "/title/00010000", &len, &pos), 0);
    CHECK_EQ(len, 1);
    CHECK_EQ(pos, 6);
    rl_wii_nand_free(other);
    char link[128];
    snprintf(link, sizeof link, "%s%s/alias", root, DATA);
    CHECK_EQ(symlink("slot", link), 0);
    CHECK_EQ(rl_wii_nand_open(n, DATA "/alias", 1), -102);
    CHECK_EQ(unlink(link), 0);
    CHECK_EQ(rl_wii_nand_create(n, DATA "/sub", true, &a), 0);
    CHECK_EQ(rl_wii_nand_create(n, DATA "/sub/file", false, &a), -102);
    a.owner = 3;
    CHECK_EQ(rl_wii_nand_setattr(n, DATA "/sub", &a), 0);
    CHECK_EQ(rl_wii_nand_create(n, DATA "/sub/file", false, &a), 0);
    CHECK_EQ(rl_wii_nand_delete(n, DATA "/sub"), 0);
    CHECK_EQ(rl_wii_nand_delete(n, SLOT), 0);
    CHECK_EQ(rl_wii_nand_open(n, SLOT, 1), -106);
    rl_wii_nand_free(n);
    cleanup(root);
}
