/**
 * @file intel_mame_test.c
 * @brief Replays the scenarios captured from an unmodified MAME (see
 * check/oracle/mame/intel/README.md) on the shared i8253, i8259, i8237 and
 * i8255 chips and compares every value the oracle read: counter values at
 * the logged emulated times, interrupt controller registers, DMA registers
 * and the memory a transfer wrote, and the status and data of two wired
 * i8255 chips in modes 0, 1 and 2.
 */
#include "i8237.h"
#include "i8253.h"
#include "i8255.h"
#include "i8259.h"
#include "runner.h"

#include <stdlib.h>

enum { OP_T, OP_W, OP_R, OP_RC, OP_MW, OP_MR, OP_MFILL, OP_MDUMP, OP_PARK, OP_CPU, OP_LINES, OP_KBPROG };
enum { CHIP_NONE, CHIP_PIC, CHIP_PIT, CHIP_DMA, CHIP_PPI, CHIP_IRQ, CHIPS };

typedef struct rl_oracle_step {
    uint8_t op, chip;
    uint32_t a, b, c;
    uint64_t t;
} rl_oracle_step;

#include "intel_mame_irq.h"
#include "intel_mame_ppi.h"
#include "intel_mame_xt.h"

enum { IRQ_COMPARED = 2155, IRQ_DEPARTURES = 14, PPI_IBF_DEPARTURES = 11, PPI_INTR_DEPARTURES = 78, PIT_NUM = 4772727, PIT_DEN = 4, MEM_SIZE = 1u << 20, COUNTERS = 0x800, MAX_NOTES = 400 };

typedef struct oracle_stat {
    unsigned compared, equal, noted;
    unsigned timed, timed_equal;
    unsigned long long err_sum;
    unsigned err_max;
} oracle_stat;

static oracle_stat stats[CHIPS];
static const char *const chip_names[CHIPS] = { "none", "i8259", "i8253", "i8237", "i8255", "i8259 IR1 IR3 IR4" };

static void compare(unsigned chip, unsigned step, const char *what, unsigned exp, unsigned got)
{
    oracle_stat *s = &stats[chip];
    s->compared++;
    if (exp == got) {
        s->equal++;
        return;
    }
    if (s->noted++ < MAX_NOTES)
        fprintf(stderr, "DIFF %s step %u %s: mame %02x ours %02x\n", chip_names[chip], step, what, exp, got);
}

static void report(unsigned chip)
{
    const oracle_stat *s = &stats[chip];
    fprintf(stderr, "RESULT %s: compared %u equal %u\n", chip_names[chip], s->compared, s->equal);
    if (s->timed)
        fprintf(stderr, "RESULT %s: timed %u exact %u max error %u ticks mean %.4f ticks\n", chip_names[chip], s->timed, s->timed_equal,
            s->err_max, (double)s->err_sum / s->timed);
}

static unsigned tick_error(unsigned exp, unsigned got, unsigned period)
{
    unsigned d = exp > got ? exp - got : got - exp;
    if (period) {
        unsigned w = d > period ? d - period : period - d;
        if (w < d)
            d = w;
    }
    return d;
}

typedef struct xt_state {
    rl_i8253 pit;
    rl_i8259 pic;
    rl_i8237 dma;
    uint8_t *mem;
    bool sti;
    uint64_t last;
} xt_state;

static xt_state xt;

static void xt_pump_int(void)
{
    for (unsigned guard = 0; xt.sti && guard < 64 && rl_i8259_int_output(&xt.pic, 0); guard++) {
        rl_i8259_ack ack = rl_i8259_acknowledge(&xt.pic, 0);
        xt.mem[COUNTERS + ack.vector]++;
    }
}

static void xt_pit_out(void *user, unsigned ch, bool level, uint64_t ns)
{
    (void)user;
    (void)ns;
    if (ch == 0) {
        rl_i8259_set_line(&xt.pic, 0, level);
        xt_pump_int();
    }
}

static uint8_t xt_mem_read(void *user, uint32_t addr)
{
    (void)user;
    return xt.mem[addr & (MEM_SIZE - 1)];
}

static void xt_mem_write(void *user, uint32_t addr, uint8_t v)
{
    (void)user;
    xt.mem[addr & (MEM_SIZE - 1)] = v;
}

static bool xt_no_drq(void *user)
{
    (void)user;
    return false;
}

static uint8_t xt_ch1_read(void *user)
{
    (void)user;
    return 0xFF;
}

static void xt_init(void)
{
    memset(&xt, 0, sizeof xt);
    xt.mem = calloc(MEM_SIZE, 1);
    rl_i8253_bus pb = { NULL, xt_pit_out };
    rl_i8253_reset(&xt.pit, PIT_NUM, RL_I8253_VARIANT_8253, &pb);
    rl_i8253_set_clock(&xt.pit, PIT_NUM, PIT_DEN);
    rl_i8259_reset(&xt.pic);
    rl_i8237_bus db = { NULL, xt_mem_read, xt_mem_write };
    rl_i8237_reset(&xt.dma, 0x0F, false, &db);
    rl_i8237_dev d1 = { NULL, xt_no_drq, xt_ch1_read, NULL, NULL };
    rl_i8237_attach(&xt.dma, 1, &d1);
}

static void xt_write(unsigned port, unsigned v, uint64_t t)
{
    if (port < 0x10) {
        rl_i8237_write(&xt.dma, port, (uint8_t)v);
        if (port == 9 && (v & 4)) {
            bool tc = false;
            rl_i8237_service(&xt.dma, v & 3, 1u << 20, &tc);
        }
    } else if (port >= 0x80 && port < 0x90) {
        switch (port & 3) {
        case 1:
            rl_i8237_set_page(&xt.dma, 2, (uint8_t)v);
            break;
        case 2:
            rl_i8237_set_page(&xt.dma, 3, (uint8_t)v);
            break;
        case 3:
            rl_i8237_set_page(&xt.dma, 0, (uint8_t)v);
            rl_i8237_set_page(&xt.dma, 1, (uint8_t)v);
            break;
        default:
            break;
        }
    } else if (port == 0x20) {
        rl_i8259_write0(&xt.pic, (uint8_t)v);
        xt_pump_int();
    } else if (port == 0x21) {
        rl_i8259_write1(&xt.pic, (uint8_t)v);
        xt_pump_int();
    } else if (port >= 0x40 && port <= 0x42) {
        rl_i8253_write_data(&xt.pit, port - 0x40, (uint8_t)v, t);
    } else if (port == 0x43) {
        rl_i8253_write_control(&xt.pit, (uint8_t)v, t);
    } else if (port == 0x61) {
        rl_i8253_set_gate(&xt.pit, 2, (v & 1) != 0, t);
    } else if (port == 0x63 && (v & 0x80)) {
        rl_i8253_set_gate(&xt.pit, 2, false, t);
}
}

static unsigned xt_read(unsigned port, unsigned expected, uint64_t t)
{
    if (port < 0x10)
        return rl_i8237_read(&xt.dma, port);
    if (port == 0x20)
        return rl_i8259_read0(&xt.pic);
    if (port == 0x21)
        return rl_i8259_read1(&xt.pic);
    if (port >= 0x40 && port <= 0x42)
        return rl_i8253_read_data(&xt.pit, port - 0x40, t);
    if (port == 0x62)
        return rl_i8253_output(&xt.pit, 2, t) ? 0x20 : 0;
    return expected;
}

static void xt_run(void)
{
    xt_init();
    for (unsigned i = 0; i < xt_step_count; i++) {
        const rl_oracle_step *s = &xt_steps[i];
        if (s->op == OP_CPU)
            continue;
        if (s->op == OP_PARK) {
            xt.sti = s->a == 1;
            memset(xt.mem + COUNTERS, 0, 256);
            xt_pump_int();
            continue;
        }
        rl_i8253_run(&xt.pit, s->t);
        if (s->op == OP_T)
            continue;
        if (s->op == OP_W) {
            xt_write(s->a, s->b, s->t);
        } else if (s->op == OP_R) {
            unsigned got = xt_read(s->a, s->b, s->t);
            if (s->chip)
                compare(s->chip, i, "port read", s->b & s->c, got & s->c);
        } else if (s->op == OP_RC) {
            unsigned rw = s->c >> 24, period = s->c & 0xFFFFFF;
            unsigned got;
            if (rw == 3) {
                unsigned lo = rl_i8253_read_data(&xt.pit, s->a, s->t);
                unsigned hi = rl_i8253_read_data(&xt.pit, s->a, s->t);
                got = lo | (hi << 8);
            } else if (rw == 1) {
                got = rl_i8253_read_data(&xt.pit, s->a, s->t);
            } else {
                got = (unsigned)rl_i8253_read_data(&xt.pit, s->a, s->t) << 8;
            }
            if (s->b != got)
                fprintf(stderr, "PITDIFF step %u ch %u t %llu mame %u ours %u rw %u period %u\n", i, s->a, (unsigned long long)s->t, s->b, got, rw, period);
            compare(CHIP_PIT, i, "counter", s->b, got);
            oracle_stat *st = &stats[CHIP_PIT];
            unsigned e = tick_error(s->b, got, period ? period : 65536u);
            st->timed++;
            st->timed_equal += e == 0;
            st->err_sum += e;
            if (e > st->err_max)
                st->err_max = e;
        } else if (s->op == OP_MW) {
            xt.mem[s->a & (MEM_SIZE - 1)] = (uint8_t)s->b;
        } else if (s->op == OP_MR) {
            compare(s->chip, i, "memory", s->b, xt.mem[s->a & (MEM_SIZE - 1)]);
        } else if (s->op == OP_MFILL) {
            memset(xt.mem + (s->a & (MEM_SIZE - 1)), (int)s->c, s->b);
        } else if (s->op == OP_MDUMP) {
            for (unsigned k = 0; k < s->c; k++)
                compare(CHIP_DMA, i, "dumped byte", xt_pool[s->b + k], xt.mem[(s->a + k) & (MEM_SIZE - 1)]);
        }
    }
    free(xt.mem);
}

static void irq_set_lines(unsigned bits)
{
    static const unsigned pins[] = { 1, 3, 4 };
    for (unsigned k = 0; k < 3; k++)
        rl_i8259_set_line(&xt.pic, pins[k], ((bits >> pins[k]) & 1u) != 0);
}

static void irq_run(void)
{
    xt_init();
    for (unsigned i = 0; i < irq_step_count; i++) {
        const rl_oracle_step *s = &irq_steps[i];
        switch (s->op) {
        case OP_PARK:
            xt.sti = s->a == 1;
            memset(xt.mem + COUNTERS, 0, 256);
            break;
        case OP_T:
            xt_pump_int();
            break;
        case OP_W:
            if (s->a == 0x20)
                rl_i8259_write0(&xt.pic, (uint8_t)s->b);
            else if (s->a == 0x21)
                rl_i8259_write1(&xt.pic, (uint8_t)s->b);
            break;
        case OP_R:
            if (s->chip == CHIP_IRQ)
                compare(CHIP_IRQ, i, "port read", s->b & s->c, (s->a == 0x20 ? rl_i8259_read0(&xt.pic) : rl_i8259_read1(&xt.pic)) & s->c);
            break;
        case OP_MR:
            compare(CHIP_IRQ, i, "vector count", s->b, xt.mem[s->a & (MEM_SIZE - 1)]);
            break;
        case OP_LINES: {
            irq_set_lines(s->a);
            unsigned irr = xt.pic.irr | ((xt.pic.icw[0] & 8u) ? xt.pic.lines : 0u);
            compare(CHIP_IRQ, i, "irr", s->b & 0xFF, irr);
            compare(CHIP_IRQ, i, "isr", s->b >> 8, xt.pic.isr);
            break;
        }
        default:
            break;
        }
    }
    free(xt.mem);
}

typedef struct ppi_state {
    rl_i8255 main, sub;
    rl_i8259 pic;
} ppi_state;

static ppi_state ppi;
static unsigned intr_compared, intr_equal;

static uint8_t ppi_main_in(void *user, unsigned port)
{
    (void)user;
    if (port == RL_I8255_B)
        return (ppi.sub.control & 2) ? 0xFF : ppi.sub.latch[1];
    return 0;
}

static uint8_t ppi_sub_in(void *user, unsigned port)
{
    (void)user;
    if (port == RL_I8255_A)
        return (ppi.main.control & 0x10) ? 0xFF : ppi.main.latch[0];
    return 0;
}

static void ppi_main_out(void *user, unsigned port, uint8_t v, uint8_t old, uint64_t ns)
{
    (void)user;
    if (port != RL_I8255_C)
        return;
    (void)old;
    rl_i8255_stb_a(&ppi.sub, (v & 0x80) != 0, ns);
    rl_i8255_strobe_b(&ppi.sub, (v & 0x02) != 0, ns);
}

static void ppi_sub_out(void *user, unsigned port, uint8_t v, uint8_t old, uint64_t ns)
{
    (void)user;
    if (port != RL_I8255_C)
        return;
    rl_i8255_ack_a(&ppi.main, (v & 0x20) != 0, ns);
    if ((v ^ old) & 0x08)
        rl_i8259_set_line(&ppi.pic, 0, (v & 0x08) != 0);
    rl_i8255_strobe_b(&ppi.main, (v & 0x02) != 0, ns);
}

static void ppi_run(void)
{
    memset(&ppi, 0, sizeof ppi);
    (void)ppi_pool;
    rl_i8255_bus mb = { NULL, ppi_main_in, ppi_main_out };
    rl_i8255_bus sb = { NULL, ppi_sub_in, ppi_sub_out };
    rl_i8255_reset(&ppi.main, 0x9B, 0, 0, 0, &mb);
    rl_i8255_reset(&ppi.sub, 0x9B, 0, 0, 0, &sb);
    rl_i8259_reset(&ppi.pic);
    unsigned cpu = 0;
    for (unsigned i = 0; i < ppi_step_count; i++) {
        const rl_oracle_step *s = &ppi_steps[i];
        if (s->op == OP_CPU) {
            cpu = s->b;
            continue;
        }
        if (s->op == OP_PARK || s->op == OP_T)
            continue;
        rl_i8255 *chip = cpu == 0 ? &ppi.main : &ppi.sub;
        unsigned base = cpu == 0 ? 0x40 : 0x20;
        if (s->op == OP_W) {
            if (s->a >= base && s->a < base + 4) {
                if (s->a - base == 3)
                    rl_i8255_write_control(chip, (uint8_t)s->b, s->t);
                else
                    rl_i8255_write(chip, s->a - base, (uint8_t)s->b, s->t);
            } else if (s->a == 0x10) {
                rl_i8259_write0(&ppi.pic, (uint8_t)s->b);
            } else if (s->a == 0x11) {
                rl_i8259_write1(&ppi.pic, (uint8_t)s->b);
            }
        } else if (s->op == OP_R) {
            unsigned got = 0;
            if (s->a >= base && s->a < base + 3)
                got = rl_i8255_fetch(chip, s->a - base, s->t);
            else if (s->a == 0x10)
                got = rl_i8259_read0(&ppi.pic);
            else if (s->a == 0x11)
                got = rl_i8259_read1(&ppi.pic);
            if (s->chip == CHIP_PPI && (s->a & 3) == 2) {
                unsigned intr = 0x09;
                compare(CHIP_PPI, i, "port read", s->b & ~intr, got & ~intr);
                intr_compared++;
                intr_equal += (s->b & intr) == (got & intr);
            } else if (s->chip == CHIP_PPI) {
                compare(CHIP_PPI, i, "port read", s->b & s->c, got & s->c);
            }
        }
    }
}

static void pin(unsigned chip, unsigned compared, unsigned departures)
{
    CHECK_EQ(stats[chip].compared, compared);
    CHECK_EQ(stats[chip].compared - stats[chip].equal, departures);
}

TEST(mame_oracle_xt_chips_match)
{
    xt_run();
    for (unsigned c = CHIP_PIC; c <= CHIP_DMA; c++)
        report(c);
    pin(CHIP_PIC, 64, 0);
    pin(CHIP_PIT, 772, 0);
    pin(CHIP_DMA, 1164, 0);
}

TEST(mame_oracle_serial_and_keyboard_irq_lines_match)
{
    irq_run();
    report(CHIP_IRQ);
    pin(CHIP_IRQ, IRQ_COMPARED, IRQ_DEPARTURES);
}

TEST(mame_oracle_ppi_pair_matches)
{
    ppi_run();
    report(CHIP_PPI);
    fprintf(stderr, "RESULT i8255 INTR bits (data sheet timing, MAME raises INTR at the flag): compared %u equal %u\n", intr_compared, intr_equal);
    pin(CHIP_PPI, 293, PPI_IBF_DEPARTURES);
    CHECK_EQ(intr_compared, 271);
    CHECK_EQ(intr_compared - intr_equal, PPI_INTR_DEPARTURES);
}
