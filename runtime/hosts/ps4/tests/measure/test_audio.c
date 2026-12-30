#include <assert.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern int relift_test_main(const char *) __attribute__((weak));
static int mode;

int probe_open(const char *name, int flags, int perm)
{
    assert(flags == 0xb01 && perm == 0600);
    assert(!strcmp(name, "/data/control/audio-state.txt"));
    return open("audio-state.txt", O_WRONLY | O_EXCL | O_CREAT | O_NOFOLLOW, perm);
}

int sceKernelUsleep(unsigned us) { return usleep(us); }
int sceAudioOutInit(void) { return 0; }
int sceAudioOutOpen(int user, int type, int index, unsigned n, unsigned hz, unsigned format)
{
    assert(user == 255 && !type && !index && n == 512 && hz == 48000 && format == 1);
    return 7;
}
int sceAudioOutClose(int id) { assert(id == 7); return 0; }
int sceAudioOutOutput(int id, const void *p)
{
    assert(id == 7);
    if (mode == 2) for (;;) pause();
    if (p) assert(!memcmp(p, (uint8_t[2048]){0}, 2048));
    return 512;
}
int sceAudioOutGetPortState(int id, void *out)
{
    assert(id == 7);
    memset(out, 0x42, mode == 1 ? 33 : 16);
    return 0;
}
int sceAudioOutGetSystemState(void *out) { memset(out, 0x12, 4); return 0; }
int sceAudioOutGetLastOutputTime(int id, uint64_t *p) { assert(id == 7); *p = 1; return 0; }

int main(void)
{
    if (!relift_test_main) { puts("missing audio entry"); return 1; }
    assert(relift_test_main(NULL) && relift_test_main("") && relift_test_main("/data/../bad") &&
           relift_test_main("/data/..") && relift_test_main("/data/control/"));
    for (mode = 0; mode < 3; ++mode) {
        pid_t pid = fork();
        assert(pid >= 0);
        if (!pid) _exit(relift_test_main("/data/control"));
        int status;
        assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status));
        assert(WEXITSTATUS(status) == (mode == 2 ? 124 : mode));
        assert(relift_test_main("/data/control"));
        FILE *f = fopen("audio-state.txt", "r");
        char data[8193] = {0};
        assert(f && fread(data, 1, 8192, f) > 0 && !fclose(f));
        assert(strstr(data, mode == 2 ? "begin output\ntimeout\n" : mode ? "guard-failed\nbegin close\nrc-le 00000000\nfailed\n" : "recorded\n"));
        if (!mode) {
            assert(strlen(data) == 1638 && strstr(data, "42424242") && strstr(data, "begin closed-stamp\n"));
            assert(strstr(data, "begin output\nrc-le 00020000\n") && strstr(data, "begin drain\nrc-le 00020000\n"));
        }
        assert(!rename("audio-state.txt", mode == 0 ? "control-state" : mode == 1 ? "guard-state" : "timeout-state"));
    }
    puts("host control: paths, exclusive creation, guard rejection and worker deadline");
}
