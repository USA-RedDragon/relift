#define PROBE "audio-ajm"
#include "audio_record.h"

extern int sceAjmInitialize(uint64_t, uint32_t *);
extern int sceAjmModuleRegister(uint32_t, uint32_t, uint64_t);
extern int sceAjmInstanceCreate(uint32_t, uint32_t, uint64_t, uint32_t *);
extern void *sceAjmBatchJobControlBufferRa(uint8_t *, uint32_t, uint64_t, const uint8_t *, size_t, uint32_t *, size_t, uint64_t);
extern int sceAjmBatchStartBuffer(uint32_t, void *, size_t, int, void *, uint32_t *);
extern int sceAjmBatchWait(uint32_t, uint32_t, unsigned, void *);
extern int sceAjmInstanceDestroy(uint32_t, uint32_t);
extern int sceAjmFinalize(uint32_t);

static int trial(unsigned index)
{
    static const char *const names[] = {"fe7007f0/8\n", "fe7007f0/4\n", "fe700590/8\n", "fe700590/4\n"};
    static _Alignas(16) uint8_t arena[4096], error[288], config[64];
    static _Alignas(16) uint32_t context[16], instance[16], job[16], ticket[16];
    text(names[index]);
    fill(context, sizeof context, 0x67);
    fill(instance, sizeof instance, 0x67);
    fill(job, sizeof job, 0x67);
    fill(ticket, sizeof ticket, 0x67);
    fill(error, sizeof error, 0x67);
    fill(arena, sizeof arena, 0x67);
    fill(arena + 16, 48, 0);
    fill(config, sizeof config, 0x67);
    unsigned length = index & 1 ? 4 : 8;
    fill(config + 16, length, 0);
    config[16] = 0xfe;
    config[17] = 0x70;
    config[18] = index < 2 ? 7 : 5;
    config[19] = index < 2 ? 0xf0 : 0x90;
    text("begin init\n");
    if (result(sceAjmInitialize(0, context + 4)) || !guarded(context, 4) || context[4] == 0x67676767) return 1;
    uint32_t id = context[4];
    text("begin register\n");
    if (result(sceAjmModuleRegister(id, 1, 0))) return 1;
    text("begin create\n");
    if (result(sceAjmInstanceCreate(id, 1, 0x409, instance + 4)) || !guarded(instance, 4) || instance[4] == 0x67676767) return 1;
    text("begin control\n");
    void *end = sceAjmBatchJobControlBufferRa(arena + 16, instance[4], 0x6001, config + 16, length, job + 4, 8, 0);
    if (end != arena + 64 || !guarded(arena, 48) || !guarded(job, 8) || !guarded(config, length)) return 1;
    text("cursor 48\nbegin start\n");
    if (result(sceAjmBatchStartBuffer(id, arena + 16, 48, 40, error + 16, ticket + 4))) return 1;
    if (!guarded(ticket, 4) || ticket[4] == 0x67676767) _exit(125);
    text("begin wait\n");
    if (result(sceAjmBatchWait(id, ticket[4], 250, error + 16))) {
        text("wait-incomplete\n");
        return 2;
    }
    if (!guarded(error, 32) || !guarded(job, 8) || !guarded(arena, 48) || !guarded(config, length)) return 1;
    text("job-le ");
    hex(job + 4, 8);
    text("begin destroy\n");
    if (result(sceAjmInstanceDestroy(id, instance[4]))) return 1;
    text("begin finalize\n");
    if (result(sceAjmFinalize(id))) return 1;
    return !index && (job[4] || job[5]);
}

static int collect(void)
{
    for (unsigned i = 0; i < 4; ++i) {
        int rc = trial(i);
        if (rc) return rc;
    }
    return 0;
}
