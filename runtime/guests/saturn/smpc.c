/**
 * @file smpc.c
 * @brief The SMPC: IREG, COMREG, OREG, SR, SF and the I/O port registers on
 * the odd bytes of 0x00100000; the reset-able system commands (MSHON,
 * SSHON, SSHOFF, SNDON, SNDOFF, CDON, CDOFF, SYSRES, CKCHG352, CKCHG320,
 * NMIREQ, RESENAB, RESDISA), INTBACK (the status report, then the
 * peripheral report for two standard pads after a continue request, or a
 * break), SETTIME, SETSMEM and the RTC.
 *
 * Fresh C from the SMPC User's Manual ST-169-R1 (chapter 1 registers,
 * chapter 2 commands and their execution times, chapter 3 peripheral data
 * formats). Each command completes after the manual's maximum execution time
 * (30 or 40 microseconds, 70 for SETTIME, 100 milliseconds for SYSRES and the
 * clock changes); INTBACK's status report lands 300 microseconds after the
 * command (manual p.17) and its peripheral report 1 millisecond after the
 * continue request. Completion clears SF and writes the command code to
 * OREG31; INTBACK raises the SMPC interrupt (SCU source 7) with each report
 * and keeps SF set while a continue may follow.
 *
 * The RTC counts from the configured start (a fixed epoch for tests, else
 * the host clock at power on) at the SH-2 clock; SETTIME moves it.
 */
#include "saturn_int.h"

enum {
    REG_IREG0 = 0,
    REG_COMREG = 15,
    REG_OREG0 = 16,
    REG_SR = 48,
    REG_SF = 49,
    REG_PDR1 = 58,
    REG_PDR2 = 59,
    REG_DDR1 = 60,
    REG_DDR2 = 61,
    REG_IOSEL = 62,
    REG_EXLE = 63,
};

enum {
    CMD_MSHON = 0x00,
    CMD_SSHON = 0x02,
    CMD_SSHOFF = 0x03,
    CMD_SNDON = 0x06,
    CMD_SNDOFF = 0x07,
    CMD_CDON = 0x08,
    CMD_CDOFF = 0x09,
    CMD_SYSRES = 0x0D,
    CMD_CKCHG352 = 0x0E,
    CMD_CKCHG320 = 0x0F,
    CMD_INTBACK = 0x10,
    CMD_SETTIME = 0x16,
    CMD_SETSMEM = 0x17,
    CMD_NMIREQ = 0x18,
    CMD_RESENAB = 0x19,
    CMD_RESDISA = 0x1A,
};

void sat_smpc_reset(rl_saturn *m)
{
    sat_smpc *s = &m->smpc;
    sat_event ev = s->ev;
    int64_t base = s->rtc_base;
    *s = (sat_smpc){0};
    s->ev = ev;
    s->rtc_base = base;
    s->resd = true;
    s->cd_on = true;
}

/** @brief Execution time of cmd in microseconds (manual tables 2.1 to 2.3, maximum). */
static uint64_t exec_us(uint8_t cmd)
{
    static const struct {
        uint8_t cmd;
        uint32_t us;
    } times[] = {
        {CMD_CDON, 40},       {CMD_CDOFF, 40},        {CMD_SETSMEM, 40},      {CMD_SETTIME, 70},
        {CMD_SYSRES, 100000}, {CMD_CKCHG352, 100000}, {CMD_CKCHG320, 100000}, {CMD_INTBACK, 300},
    };
    for (size_t i = 0; i < sizeof times / sizeof times[0]; i++)
        if (times[i].cmd == cmd)
            return times[i].us;
    return 30;
}

static int64_t days_from_civil(int64_t y, unsigned mo, unsigned d)
{
    y -= mo <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153u * (mo + (mo > 2 ? (unsigned)-3 : 9u)) + 2u) / 5u + d - 1u;
    unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static void civil_from_days(int64_t z, int64_t *y, unsigned *mo, unsigned *d)
{
    z += 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
    unsigned doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    unsigned mp = (5u * doy + 2u) / 153u;
    *d = doy - (153u * mp + 2u) / 5u + 1u;
    *mo = mp < 10 ? mp + 3u : mp - 9u;
    *y = (int64_t)yoe + era * 400 + (*mo <= 2);
}

static uint8_t bcd(unsigned v) { return (uint8_t)((v / 10u % 10u) << 4 | v % 10u); }
static unsigned unbcd(uint8_t v) { return (v >> 4) * 10u + (v & 15u); }

static int64_t rtc_seconds(rl_saturn *m, uint64_t now)
{
    uint64_t hz = rl_saturn_hz(m);
    uint64_t ticks = now > m->smpc.rtc_tick ? now - m->smpc.rtc_tick : 0;
    return m->smpc.rtc_base + (int64_t)(ticks / hz);
}

void sat_smpc_rtc(rl_saturn *m, uint64_t now, uint8_t out[7])
{
    int64_t t = rtc_seconds(m, now);
    int64_t days = t >= 0 ? t / 86400 : (t - 86399) / 86400;
    int64_t secs = t - days * 86400;
    int64_t y;
    unsigned mo, d;
    civil_from_days(days, &y, &mo, &d);
    unsigned wd = (unsigned)((days % 7 + 11) % 7);
    out[0] = bcd((unsigned)(y / 100));
    out[1] = bcd((unsigned)(y % 100));
    out[2] = (uint8_t)(wd << 4 | mo);
    out[3] = bcd(d);
    out[4] = bcd((unsigned)(secs / 3600));
    out[5] = bcd((unsigned)(secs / 60 % 60));
    out[6] = bcd((unsigned)(secs % 60));
}

static void settime(rl_saturn *m, uint64_t now)
{
    const uint8_t *r = m->smpc.ireg;
    int64_t y = (int64_t)unbcd(r[0]) * 100 + unbcd(r[1]);
    unsigned mo = r[2] & 15u, d = unbcd(r[3]);
    if (mo < 1 || mo > 12)
        mo = 1;
    int64_t days = days_from_civil(y, mo, d ? d : 1);
    m->smpc.rtc_base = days * 86400 + unbcd(r[4]) * 3600 + unbcd(r[5]) * 60 + unbcd(r[6]);
    m->smpc.rtc_tick = now;
    m->smpc.ste = true;
}

static void status_report(rl_saturn *m, uint64_t now)
{
    sat_smpc *s = &m->smpc;
    uint8_t *o = s->oreg;
    uint8_t rtc[7];
    sat_smpc_rtc(m, now, rtc);
    o[0] = (uint8_t)((s->ste ? 0x80u : 0) | (s->resd ? 0x40u : 0));
    for (unsigned i = 0; i < 7; i++)
        o[1 + i] = rtc[i];
    o[8] = 0;
    o[9] = m->cfg.area;
    o[10] = (uint8_t)(0x34u | (s->dotsel352 ? 0x40u : 0) | (s->mshnmi ? 0x08u : 0) | (s->sound_on ? 0 : 0x01u));
    o[11] = (uint8_t)(s->cd_on ? 0 : 0x40u);
    for (unsigned i = 0; i < 4; i++)
        o[12 + i] = s->smem[i];
    o[31] = CMD_INTBACK;
    bool pen = s->ireg[1] & 0x08u;
    s->sr = (uint8_t)(0x40u | (pen ? 0x20u : 0));
}

static void periph_report(rl_saturn *m)
{
    sat_smpc *s = &m->smpc;
    uint8_t *o = s->oreg;
    unsigned n = 0;
    for (unsigned port = 0; port < 2; port++) {
        if (!(m->cfg.pads & (1u << port))) {
            o[n++] = 0xF0u;
            continue;
        }
        uint16_t b = m->cfg.pad ? m->cfg.pad(m->cfg.opaque, port) : 0;
        uint16_t raw = (uint16_t)(~b & RL_SATURN_PAD_BUTTONS) | 0x0007u;
        o[n++] = 0xF1u;
        o[n++] = 0x02u;
        o[n++] = (uint8_t)(raw >> 8);
        o[n++] = (uint8_t)raw;
    }
    while (n < 32)
        o[n++] = 0;
    s->sr = (uint8_t)(0xC0u | (s->ireg[1] >> 4 & 0x0Fu));
}

static void post(rl_saturn *m, uint64_t when)
{
    if (m->sched)
        rl_sched_post(m->sched, &m->smpc.ev.ev, when);
}

static void finish(rl_saturn *m, uint8_t cmd, uint64_t now)
{
    sat_smpc *s = &m->smpc;
    s->oreg[31] = cmd;
    s->phase = SMPC_IDLE;
    s->sf = 0;
    switch (cmd) {
    case CMD_SSHON:
        sat_slave_power(m, true, now);
        break;
    case CMD_SSHOFF:
        sat_slave_power(m, false, now);
        break;
    case CMD_SNDON:
    case CMD_SNDOFF:
        s->sound_on = cmd == CMD_SNDON;
        if (m->cfg.sound.power)
            m->cfg.sound.power(m->cfg.sound.opaque, s->sound_on, now);
        break;
    case CMD_CDON:
    case CMD_CDOFF:
        s->cd_on = cmd == CMD_CDON;
        break;
    case CMD_SYSRES:
        if (m->cfg.sysres)
            m->cfg.sysres(m->cfg.opaque);
        break;
    case CMD_CKCHG352:
    case CMD_CKCHG320:
        sat_clock_change(m, cmd == CMD_CKCHG352, now, true);
        break;
    case CMD_NMIREQ:
        sat_nmi(m, now);
        break;
    case CMD_RESENAB:
    case CMD_RESDISA:
        s->resd = cmd == CMD_RESDISA;
        break;
    case CMD_SETTIME:
        settime(m, now);
        break;
    case CMD_SETSMEM:
        for (unsigned i = 0; i < 4; i++)
            s->smem[i] = s->ireg[i];
        break;
    default:
        break;
    }
}

static void ev_fire(rl_sched *sch, rl_event *e, uint64_t when)
{
    (void)sch;
    rl_saturn *m = ((sat_event *)e->opaque)->m;
    sat_smpc *s = &m->smpc;
    if (s->phase == SMPC_BUSY && s->cmd == CMD_INTBACK) {
        bool status = s->ireg[0] & 1u, pen = s->ireg[1] & 0x08u;
        if (status) {
            status_report(m, when);
            if (pen) {
                s->phase = SMPC_INTBACK_WAIT;
                s->cont = s->ireg[0] & 0x80u;
            } else {
                s->phase = SMPC_IDLE;
                s->sf = 0;
            }
            sat_scu_raise(m, SCU_SMPC, when);
            return;
        }
        s->phase = SMPC_INTBACK_PERIPH;
    }
    if (s->phase == SMPC_INTBACK_PERIPH) {
        periph_report(m);
        s->phase = SMPC_IDLE;
        s->sf = 0;
        sat_scu_raise(m, SCU_SMPC, when);
        return;
    }
    if (s->phase == SMPC_BUSY)
        finish(m, s->cmd, when);
}

static void command(rl_saturn *m, uint8_t cmd, uint64_t now)
{
    sat_smpc *s = &m->smpc;
    if (s->phase == SMPC_BUSY || s->phase == SMPC_INTBACK_PERIPH)
        return;
    if (s->phase == SMPC_INTBACK_WAIT && m->sched)
        rl_sched_cancel(m->sched, &s->ev.ev);
    s->commands++;
    s->cmd = cmd;
    s->phase = SMPC_BUSY;
    s->sf = 1;
    post(m, now + sat_us(m, exec_us(cmd)));
}

uint8_t sat_smpc_read(rl_saturn *m, uint32_t reg, uint64_t now)
{
    (void)now;
    sat_smpc *s = &m->smpc;
    if (reg >= REG_OREG0 && reg < REG_OREG0 + 32u)
        return s->oreg[reg - REG_OREG0];
    switch (reg) {
    case REG_SR:
        return s->sr;
    case REG_SF:
        return s->sf;
    case REG_PDR1:
    case REG_PDR2: {
        unsigned p = reg - REG_PDR1;
        return (uint8_t)((s->pdr[p] & s->ddr[p]) | (0x7Fu & ~s->ddr[p]));
    }
    default:
        return 0;
    }
}

void sat_smpc_write(rl_saturn *m, uint32_t reg, uint8_t v, uint64_t now)
{
    sat_smpc *s = &m->smpc;
    if (reg < 7u) {
        s->ireg[reg] = v;
        if (reg == 0 && s->phase == SMPC_INTBACK_WAIT) {
            if (v & 0x40u) {
                s->phase = SMPC_IDLE;
                s->sf = 0;
            } else if ((v ^ s->cont) & 0x80u) {
                s->cont = v & 0x80u;
                s->phase = SMPC_INTBACK_PERIPH;
                post(m, now + sat_us(m, 1000));
            }
        }
        return;
    }
    switch (reg) {
    case REG_COMREG:
        s->comreg = v;
        command(m, v, now);
        break;
    case REG_SF:
        s->sf = 1;
        break;
    case REG_PDR1:
    case REG_PDR2:
        s->pdr[reg - REG_PDR1] = v & 0x7Fu;
        break;
    case REG_DDR1:
    case REG_DDR2:
        s->ddr[reg - REG_DDR1] = v & 0x7Fu;
        break;
    case REG_IOSEL:
        s->iosel = v & 3u;
        break;
    case REG_EXLE:
        s->exle = v & 3u;
        break;
    default:
        break;
    }
}

int sat_smpc_attach(rl_saturn *m)
{
    m->smpc.ev = (sat_event){.ev = {.fire = ev_fire, .dev = &m->d_smpc.dev}, .m = m};
    m->smpc.ev.ev.opaque = &m->smpc.ev;
    return 0;
}
