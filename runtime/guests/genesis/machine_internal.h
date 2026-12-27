#ifndef RELIFT_GENESIS_MACHINE_INTERNAL_H
#define RELIFT_GENESIS_MACHINE_INTERNAL_H

#include "machine.h"
#include "audio.h"

#define MD_Z80_INT 16u
#define MD_Z80_RESET 17u
#define MD_Z80_RUN 18u

typedef struct md_state {
    md_machine_config cfg;
    md_audio audio;
    int16_t pcm[4096];
    size_t samples;
    uint64_t last_audio;
    sms_psg psg;
    md_ym2612 ym;
    rl_event video, request;
    uint8_t *sram;
    struct rl_thread *main_thread, *z80_thread;
    rl_cpu_table main_table, z80_table;
    struct rl_m68k_ints *main_ints;
    struct rl_z80_ints *z80_ints;
    uint8_t *mem;
    uint8_t zmem[65536];
    uint64_t release;
    bool restart, zint, irq2;
    int result;
} md_state;

int md_z80_init(md_machine *m);
void md_z80_body(rl_sched_cpu *cpu, void *arg);
void md_machine_finish(md_machine *m, int result);
void md_machine_charge(md_machine *m);

#endif
