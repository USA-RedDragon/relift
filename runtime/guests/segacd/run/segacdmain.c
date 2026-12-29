#include "segacdmain.h"

#include "genesismain.h"
#include "segacd/main_code.h"
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SEGACD_MAIN_CODE_BASE 0xFF0000u
#define SEGACD_MAIN_RAM_BYTES (sizeof ((md_bus *)0)->ram)

typedef struct segacd_run {
    segacd_machine cd;
    md_machine *md;
    md_machine_config md_cfg;
    const segacd_program *program;
    rl_rc_view main_code_view;
    rl_rc_mem *main_code_mem;
    rl_rc_cpu *main_code_cpu;
    FILE *disc;
    bool disc_error;
    uint8_t saved[SEGACD_BACKUP_BYTES];
    int16_t audio[2];
    unsigned phase;
    bool take_audio;
    uint8_t *prg_trace;
    segacd_cdd_trace cdd_trace;
    bool prg_trace_written;
    bool frame_limit_seen;
    bool sub_stop_seen;
} segacd_run;

enum {
    TRACE_SUB_NOT_ENTERED,
    TRACE_SUB_RUNNING,
    TRACE_SUB_WAIT_IRQ,
    TRACE_SUB_HALTED,
    TRACE_SUB_RETURNED,
    TRACE_SUB_OTHER,
};

static int main_code_place(void *opaque, uint64_t addr, uint16_t *src, uint64_t *off)
{
    (void)opaque;
    if (addr < SEGACD_MAIN_CODE_BASE || addr - SEGACD_MAIN_CODE_BASE >= SEGACD_MAIN_RAM_BYTES)
        return 0;
    *src = 0;
    *off = addr - SEGACD_MAIN_CODE_BASE;
    return 1;
}

static int main_code_byte(void *opaque, uint16_t src, uint64_t off)
{
    const segacd_run *run = opaque;
    return src == 0 && off < SEGACD_MAIN_RAM_BYTES ? run->md->bus.ram[off] : -1;
}

static bool main_code_init(segacd_run *run)
{
    if (!run->program->main_code)
        return true;
    const uint64_t size = SEGACD_MAIN_RAM_BYTES;
    run->main_code_view = (rl_rc_view){.opaque = run, .place = main_code_place, .byte = main_code_byte};
    run->main_code_mem = rl_rc_mem_new(&size, 1);
    if (!run->main_code_mem)
        return false;
    run->main_code_cpu = rl_rc_cpu_new(run->main_code_mem, run->program->main_code, &run->main_code_view);
    return run->main_code_cpu != NULL;
}

static void main_ram_written(void *opaque, uint32_t off, uint32_t size)
{
    const segacd_machine *cd = opaque;
    const segacd_run *run = cd->cfg.user;
    for (uint32_t page = off & ~255u; page < off + size; page += 256u)
        rl_rc_store(run->main_code_mem, 0, page);
}

int segacd_main_code_guard(rl_ctx *c, uint64_t pc)
{
    if (pc < SEGACD_MAIN_CODE_BASE)
        return RL_OK;
    const md_machine *md = c->ints ? c->ints->opaque : NULL;
    if (!md || !md->bus.exp || md->bus.exp->wram_written != main_ram_written)
        return RL_OK;
    const segacd_machine *cd = md->bus.exp->opaque;
    const segacd_run *run = cd->cfg.user;
    if (pc >= run->program->main_code_end || rl_rc_find(run->main_code_cpu, pc, 0))
        return RL_OK;
    static const char *const names[] = {"disc IP"};
    return rl_rc_missed(run->main_code_cpu, c, pc, 0, names, 1);
}

static bool disc_toc(void *opaque, segacd_toc *out)
{
    segacd_run *run = opaque;
    *out = *run->program->toc;
    return true;
}

static bool disc_seek(segacd_run *run, int32_t lba, unsigned skip)
{
    if (lba < 0 || lba >= run->program->toc->lead_out)
        return false;
    uint64_t offset = (uint64_t)(uint32_t)lba * SEGACD_DISC_STRIDE + skip;
    if (offset > LONG_MAX || fseek(run->disc, (long)offset, SEEK_SET) != 0) {
        run->disc_error = true;
        return false;
    }
    return true;
}

static bool disc_raw(void *opaque, int32_t lba, uint8_t *out, bool *edc_verified)
{
    segacd_run *run = opaque;
    if (!disc_seek(run, lba, 0))
        return false;
    if (fread(out, 1, SEGACD_DISC_RAW_BYTES, run->disc) == SEGACD_DISC_RAW_BYTES) {
        int flags = fgetc(run->disc);
        if (flags >= 0 && !(flags & ~SEGACD_DISC_FLAGS)) {
            *edc_verified = (flags & SEGACD_DISC_EDC_VERIFIED) != 0;
            return true;
        }
    }
    run->disc_error = true;
    return false;
}

static bool disc_subcode(void *opaque, int32_t lba, uint8_t *out)
{
    segacd_run *run = opaque;
    if (!disc_seek(run, lba, SEGACD_DISC_RAW_BYTES))
        return false;
    int flags = fgetc(run->disc);
    if (flags >= 0 && !(flags & ~SEGACD_DISC_FLAGS)) {
        if (!(flags & SEGACD_DISC_SUB_PRESENT))
            return false;
        if (fread(out, 1, SEGACD_DISC_SUB_BYTES, run->disc) == SEGACD_DISC_SUB_BYTES)
            return true;
    }
    run->disc_error = true;
    return false;
}

static FILE *disc_open(const segacd_program *p)
{
    char dir[4096], path[4096];
    if (!rl_exe_dir(dir, sizeof dir))
        return NULL;
    int n = snprintf(path, sizeof path, "%s/%s", dir, p->disc_asset);
    if (n < 0 || (size_t)n >= sizeof path)
        return NULL;
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    uint64_t len = (uint64_t)(uint32_t)p->toc->lead_out * SEGACD_DISC_STRIDE;
    if (len > LONG_MAX || fseek(f, 0, SEEK_END) != 0 || ftell(f) != (long)len) {
        fclose(f);
        return NULL;
    }
    return f;
}

static bool backup_load(segacd_run *run)
{
    const char *path = run->md_cfg.save_path;
    if (!path)
        return true;
    FILE *f = rl_file_save_open(path);
    if (!f)
        return errno == ENOENT;
    bool ok = fread(run->saved, 1, sizeof run->saved, f) == sizeof run->saved &&
              fgetc(f) == EOF && !ferror(f);
    if (fclose(f) != 0)
        ok = false;
    if (ok)
        memcpy(run->cd.gate.backup, run->saved, sizeof run->saved);
    return ok;
}

static bool backup_flush(segacd_run *run)
{
    const char *path = run->md_cfg.save_path;
    return !path || !memcmp(run->saved, run->cd.gate.backup, sizeof run->saved) ||
           rl_file_save_complete(rl_file_save_write(path, run->cd.gate.backup, sizeof run->saved));
}

static void schedule(void *opaque, rl_sched_config *cfg, uint64_t *ticks_per_master)
{
    segacd_run *run = opaque;
    segacd_machine_sched_config(&run->cd, cfg);
    *ticks_per_master = run->cd.ticks_per_master;
}

static void bind_main(void *opaque, md_machine *md) { ((segacd_run *)opaque)->md = md; }

static bool boot_rom_word(const rl_ctx *c, uint64_t addr, uint64_t *word)
{
    if (!c || rl_ctx_cpu_id(c) != 0 || !c->ints || addr >= SEGACD_BIOS_BYTES || (addr & 1))
        return false;
    const md_machine *md = c->ints->opaque;
    if (!md || !md->bus.exp || !md->bus.exp->boot)
        return false;
    segacd_machine *cd = md->bus.exp->opaque;
    if (!cd->gate.bios || addr + 1 >= cd->gate.bios_size)
        return false;
    *word = segacd_gate_main_read(&cd->gate, (uint32_t)addr, 0);
    return true;
}

static bool boot_rom_fallthrough(const rl_ctx *c, uint64_t site, uint64_t target)
{
    uint64_t word;
    if (target < 2 || target - 2 != site || site == 0x70 || site == 0x72 ||
        !boot_rom_word(c, site, &word) || (word >> 12) != 2)
        return false;
    unsigned src_mode = (unsigned)(word >> 3) & 7;
    unsigned dst_mode = (unsigned)(word >> 6) & 7;
    return src_mode <= 4 && dst_mode <= 4;
}

static void sub_exit(void *opaque, int code)
{
    segacd_run *run = opaque;
    run->sub_stop_seen = true;
    md_machine_finish(run->md, code);
}

static void irq2(void *opaque)
{
    segacd_run *run = opaque;
    if (run->md)
        md_machine_irq2(run->md);
}

static int attach(void *opaque, rl_sched *s, rl_sched_cpu *main_cpu)
{
    segacd_run *run = opaque;
    if (!backup_load(run)) {
        fprintf(stderr, "relift-segacd: invalid or unreadable backup RAM save\n");
        return -1;
    }
    int id = segacd_machine_add_sub();
    if (id < 0)
        return -1;
    return segacd_machine_attach(&run->cd, s, main_cpu, (uint32_t)id,
                                 run->program->sub_units, run->program->sub_count);
}

static int spawn(void *opaque) { return segacd_machine_spawn(&((segacd_run *)opaque)->cd); }

static uint8_t sub_execution(const segacd_machine *cd);

static void frame_limit(void *opaque)
{
    segacd_run *run = opaque;
    run->frame_limit_seen = true;
    if (!run->prg_trace)
        return;
    const segacd_program *p = run->program;
    const uint8_t labels[] = {3,
        segacd_machine_poll_label(&run->cd, false, p->cart, p->cart_size, md_machine_main_context(run->md)),
        sub_execution(&run->cd) == TRACE_SUB_RUNNING ? segacd_machine_poll_label(&run->cd, true, NULL, 0, NULL) : 0,
        run->cd.main_activity, run->cd.sub_activity};
    rl_report_write_private("segacd-poll-tail", (const char *)labels, sizeof labels);
}

static uint8_t sub_execution(const segacd_machine *cd)
{
    if (!cd->sub_entered || !cd->sub_thread)
        return TRACE_SUB_NOT_ENTERED;
    switch (cd->sub_thread->ctx->pstate) {
    case 1: return TRACE_SUB_WAIT_IRQ;
    case 2: return TRACE_SUB_HALTED;
    default: break;
    }
    if (!cd->sub_done)
        return TRACE_SUB_RUNNING;
    return cd->sub_rc == RL_OK ? TRACE_SUB_RETURNED : TRACE_SUB_OTHER;
}

static void stop(void *opaque)
{
    segacd_run *run = opaque;
    segacd_machine *cd = &run->cd;
    if (run->prg_trace && !run->prg_trace_written) {
        run->prg_trace_written = true;
        if (cd->cfg.cdd_trace)
            rl_report_write_private("segacd-cdd-samples", (const char *)run->cdd_trace.flags,
                                    sizeof run->cdd_trace.flags);
        run->prg_trace[SEGACD_PRG_TRACE_BYTES] = cd->sub_released;
        run->prg_trace[SEGACD_PRG_TRACE_BYTES + 1u] = run->frame_limit_seen ? 1u : run->sub_stop_seen ? 2u : 0u;
        run->prg_trace[SEGACD_PRG_TRACE_BYTES + 2u] = sub_execution(cd);
        rl_report_write_private("segacd-prg-writers", (const char *)run->prg_trace, SEGACD_PRG_TRACE_BYTES + 3u);
    }
    if (cd->sub_cpu && rl_sched_current(cd->sched) != cd->sub_cpu)
        rl_sched_leave(cd->sub_cpu);
}

static int16_t saturate(int32_t n)
{
    return (int16_t)(n > INT16_MAX ? INT16_MAX : n < INT16_MIN ? INT16_MIN : n);
}

static void mix_audio(void *opaque, uint64_t master, int16_t *samples, size_t frames)
{
    segacd_run *run = opaque;
    segacd_machine_catch_up(&run->cd, segacd_machine_tick_of_master(&run->cd, master));
    for (size_t i = 0; i < frames; ++i) {
        if (run->take_audio) {
            if (segacd_machine_audio_drain(&run->cd, run->audio, 1) != 1)
                run->audio[0] = run->audio[1] = 0;
        }
        samples[i * 2] = saturate((int32_t)samples[i * 2] + run->audio[0]);
        samples[i * 2 + 1] = saturate((int32_t)samples[i * 2 + 1] + run->audio[1]);
        run->phase += 147;
        run->take_audio = run->phase >= 160;
        if (run->take_audio)
            run->phase -= 160;
    }
}

int segacd_main(const segacd_program *program, int argc, char **argv)
{
    uint32_t end = program->main_code_end;
    if ((program->main_code != NULL) != (end != 0) ||
        (end && (end <= SEGACD_MAIN_CODE_BASE || end - SEGACD_MAIN_CODE_BASE > SEGACD_MAIN_RAM_BYTES)))
        return 1;
    segacd_run *run = calloc(1, sizeof *run);
    if (!run)
        return 1;
    run->program = program;
    run->disc = program->disc_asset ? disc_open(program) : NULL;
    if (!run->disc && (program->disc_asset || !program->cart)) {
        fprintf(stderr, "relift-segacd: missing or invalid disc data %s\n",
                program->disc_asset ? program->disc_asset : "");
        free(run);
        return 1;
    }
    const char *trace = getenv("RELIFT_SEGACD_PRG_TRACE");
    if (program->cart && program->sub_code && trace && strcmp(trace, "1") == 0)
        run->prg_trace = calloc(SEGACD_PRG_TRACE_BYTES + 3u, 1);
    segacd_machine_config cd_cfg = {.user = run, .main_irq2 = irq2,
        .master_hz = program->pal ? MD_MCLK_PAL : MD_MCLK_NTSC,
        .sub_code = program->sub_code, .sub_code_end = program->sub_code_end,
        .later_base = program->later_base, .later_end = program->later_end,
        .sub_exit = program->sub_code ? sub_exit : NULL, .prg_trace = run->prg_trace,
        .mode1_guard = program->cart && program->sub_code};
    if (run->prg_trace && program->cart_size >= 0x160u &&
        memcmp(program->cart + 0x150u, "RELIFT CDD PROBE", 16) == 0)
        cd_cfg.cdd_trace = &run->cdd_trace;
    if (segacd_machine_init(&run->cd, &cd_cfg)) {
        if (run->disc)
            fclose(run->disc);
        free(run->prg_trace);
        free(run);
        return 1;
    }
    int rc = 1;
    if (!main_code_init(run))
        goto cleanup;
    segacd_machine_set_bios(&run->cd, program->bios, SEGACD_BIOS_BYTES);
    segacd_disc_ops disc = {run, disc_toc, disc_raw, disc_subcode};
    segacd_machine_insert_disc(&run->cd, run->disc ? &disc : NULL);
    md_machine_expansion expansion = {.opaque = run, .sched_config = schedule,
        .bind = bind_main, .attach = attach, .spawn = spawn, .stop = stop,
        .frame_limit = frame_limit, .mix_audio = mix_audio};
    run->md_cfg = (md_machine_config){.pal = program->pal, .japan = program->japan,
        .cart = {.rom = program->cart, .rom_size = program->cart_size},
        .expansion = &expansion, .main_units = program->main_units, .main_count = program->main_count,
        .z80_units = program->z80_unit ? &program->z80_unit : NULL, .z80_count = program->z80_unit != NULL,
        .guest_name = "segacd", .pending_exit_status = program->main_code || program->sub_code};
    segacd_machine_expansion(&run->cd, &expansion.exp, &run->md_cfg.cart);
    if (run->main_code_mem)
        expansion.exp.wram_written = main_ram_written;
    run->take_audio = true;
    if (!program->cart)
        rl_report_set_code_view(boot_rom_word, 2, boot_rom_fallthrough);
    rc = md_main(&run->md_cfg, program->title, program->id, true, argc, argv);
    rl_report_set_code_view(NULL, 0, NULL);
    if (!rc && !backup_flush(run)) {
        fprintf(stderr, "relift-segacd: unable to save backup RAM\n");
        rc = 1;
    }
cleanup:
    if ((run->disc && fclose(run->disc) != 0) || run->disc_error) {
        fprintf(stderr, "relift-segacd: disc data became unreadable\n");
        rc = 1;
    }
    rl_rc_cpu_free(run->main_code_cpu);
    rl_rc_mem_free(run->main_code_mem);
    segacd_machine_free(&run->cd);
    free(run->prg_trace);
    free(run);
    return rc;
}
