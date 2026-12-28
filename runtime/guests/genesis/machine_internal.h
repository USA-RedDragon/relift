#ifndef RELIFT_GENESIS_MACHINE_INTERNAL_H
#define RELIFT_GENESIS_MACHINE_INTERNAL_H

#include "machine.h"
#include "audio.h"

#define MD_Z80_INT 16u
#define MD_Z80_RESET 17u
#define MD_Z80_RUN 18u
#define MD_MAIN_RESET 19u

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
    bool reset_button, cart_vres, main_reset;
    int result;
} md_state;

static inline bool md_machine_vres(const md_machine *m)
{
    return m->state->reset_button || m->state->cart_vres;
}

static inline bool md_machine_z80_runs(const md_machine *m)
{
    return !md_machine_vres(m) && md_bus_z80_runs(&m->bus);
}

int md_z80_init(md_machine *m);
void md_z80_body(rl_sched_cpu *cpu, void *arg);
void md_machine_charge(md_machine *m);

#endif
