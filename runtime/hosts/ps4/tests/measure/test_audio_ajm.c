#include <assert.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

extern int relift_test_main(const char *) __attribute__((weak));
static unsigned mode, trials, waits;
static uint32_t *reply;

int probe_open(const char *path, int flags, int perm)
{
    assert(flags == 0xb01 && perm == 0600 && !strcmp(path, "/data/control/audio-ajm.txt"));
    return open("audio-ajm.txt", O_WRONLY | O_EXCL | O_CREAT | O_NOFOLLOW, perm);
}
int sceKernelUsleep(unsigned us) { return usleep(us); }
int sceAjmInitialize(uint64_t flags, uint32_t *id) { assert(!flags); *id = 13; return 0; }
int sceAjmModuleRegister(uint32_t ctx, uint32_t codec, uint64_t flags)
{
    assert(ctx == 13 && codec == 1 && !flags);
    return 0;
}
int sceAjmInstanceCreate(uint32_t ctx, uint32_t codec, uint64_t flags, uint32_t *id)
{
    assert(ctx == 13 && codec == 1 && flags == 0x409);
    *id = 3;
    return 0;
}
void *sceAjmBatchJobControlBufferRa(uint8_t *arena, uint32_t id, uint64_t flags, const uint8_t *cfg,
                                   size_t n, uint32_t *job, size_t bytes, uint64_t ra)
{
    assert(id == 3 && flags == 0x6001 && n == (trials & 1 ? 4 : 8) && bytes == 8 && !ra);
    assert(cfg[0] == 0xfe && cfg[1] == 0x70 && cfg[2] == (trials < 2 ? 7 : 5) && cfg[3] == (trials < 2 ? 0xf0 : 0x90));
    assert(!((uintptr_t)arena & 15));
    reply = job;
    ++trials;
    return arena + (mode == 1 ? 49 : 48);
}
int sceAjmBatchStartBuffer(uint32_t ctx, void *base, size_t length, int priority, void *error, uint32_t *ticket)
{
    assert(ctx == 13 && base && length == 48 && priority == 40 && error);
    *ticket = 7;
    return 0;
}
int sceAjmBatchWait(uint32_t ctx, uint32_t ticket, unsigned timeout, void *error)
{
    assert(ctx == 13 && ticket == 7 && timeout == 250 && error);
    ++waits;
    reply[0] = trials > 2 ? 0x80000004 : 0;
    reply[1] = trials > 2 ? 0xfffe7960 : 0;
    if (mode == 2) ((uint8_t *)error)[32] = 0;
    return 0;
}
int sceAjmInstanceDestroy(uint32_t ctx, uint32_t id) { assert(ctx == 13 && id == 3); return 0; }
int sceAjmFinalize(uint32_t ctx) { assert(ctx == 13); return 0; }

int main(void)
{
    if (!relift_test_main) { puts("missing AJM entry"); return 1; }
    for (mode = 0; mode < 3; ++mode) {
        trials = waits = 0;
        assert(relift_test_main("/data/control") == (mode != 0));
        assert(waits == (mode == 1 ? 0u : mode == 2 ? 1u : 4u));
        FILE *f = fopen("audio-ajm.txt", "r");
        char log[8193] = {0};
        assert(f && fread(log, 1, 8192, f) > 0 && !fclose(f));
        assert(strstr(log, mode ? "failed\n" : "recorded\n"));
        if (!mode) assert(strlen(log) == 1052 && strstr(log, "job-le 040000806079feff\n"));
        assert(!rename("audio-ajm.txt", mode == 0 ? "control-ajm" : mode == 1 ? "cursor-ajm" : "guard-ajm"));
    }
    puts("host control: four independent AJM trials, cursor rejection and error guards");
}
