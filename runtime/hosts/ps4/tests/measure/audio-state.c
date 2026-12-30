#define PROBE "audio-state"
#include "audio_record.h"

extern int sceAudioOutInit(void);
extern int sceAudioOutOpen(int, int, int, unsigned, unsigned, unsigned);
extern int sceAudioOutOutput(int, const void *);
extern int sceAudioOutGetPortState(int, void *);
extern int sceAudioOutGetSystemState(void *);
extern int sceAudioOutGetLastOutputTime(int, uint64_t *);
extern int sceAudioOutClose(int);

static int query(int id, int kind, uint8_t value)
{
    _Alignas(16) uint8_t buf[288];
    unsigned width = kind < 2 ? 32 : 8;
    fill(buf, sizeof buf, 0x67);
    fill(buf + 16, width, value);
    text(kind == 0 ? "begin port\n" : kind == 1 ? "begin system\n" : kind == 2 ? "begin stamp\n" : "begin closed-stamp\n");
    int rc = result(kind == 0 ? sceAudioOutGetPortState(id, buf + 16) : kind == 1 ? sceAudioOutGetSystemState(buf + 16) :
                    sceAudioOutGetLastOutputTime(id, (uint64_t *)(buf + 16)));
    if (!guarded(buf, width)) return 1;
    hex(buf + 16, width);
    return kind != 3 && rc;
}

static int collect(void)
{
    static const int16_t silent[1024];
    text("begin init\n");
    if (result(sceAudioOutInit())) return 1;
    text("begin open\n");
    int id = result(sceAudioOutOpen(255, 0, 0, 512, 48000, 1));
    if (id < 0) return 1;
    int failed = 0;
    for (unsigned phase = 0; phase < 3 && !failed; ++phase) {
        if (phase) {
            text(phase == 1 ? "begin output\n" : "begin drain\n");
            failed = result(sceAudioOutOutput(id, phase == 1 ? silent : NULL)) != 512;
        }
        for (int kind = 0; kind < 3 && !failed; ++kind)
            failed = query(id, kind, 0x5a) || query(id, kind, 0xa5);
    }
    text("begin close\n");
    if (result(sceAudioOutClose(id)) || failed) return 1;
    return query(id, 3, 0x5a) || query(id, 3, 0xa5);
}
