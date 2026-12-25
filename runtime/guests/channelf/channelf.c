/**
 * @file channelf.c
 * @brief The Channel F machine: memory map, ports, boards, frame clock and
 * the F8 runtime's hooks. Relift's own code from the public hardware notes;
 * the 3853 and the 2102 are in f3853.c and cart.c.
 */
#include "channelf.h"

#include <relift/abi_core.h>

#include <string.h>

static bool rom_fits(channelf_board board, size_t len)
{
    switch (board) {
    case CHANNELF_BOARD_MULTI:
        return len == CHANNELF_MULTI_SIZE;
    case CHANNELF_BOARD_RAM3853:
        return len > 0 && len <= CHANNELF_ROM3853_MAX;
    default:
        return len > 0 && len <= CHANNELF_ROM_MAX;
    }
}

static void map_bank(channelf *m)
{
    for (uint16_t i = 0; i < CHANNELF_MULTI_WINDOW; i++)
        m->mem[CHANNELF_CART_BASE + i] = m->rom[channelf_multi_offset(m->bank, i)];
}

static uint8_t bus_in(void *opaque, uint8_t port, uint64_t now) { return channelf_port_in(opaque, port, now); }

static void bus_out(void *opaque, uint8_t port, uint8_t value, uint64_t now)
{
    channelf_port_out(opaque, port, value, now);
}

static uint16_t bus_vector(void *opaque, uint64_t now)
{
    channelf *m = opaque;
    channelf_catch_up(m, now);
    return m->smi.s.acked;
}

static uint8_t ints_request(void *opaque) { return channelf_int_req(opaque) ? 1u : 0u; }

static void ints_ack(void *opaque)
{
    channelf *m = opaque;
    f3853_acknowledge(&m->smi);
}

int channelf_init(channelf *m, uint8_t *mem, const uint8_t *bios, size_t bios_len, const uint8_t *rom, size_t rom_len,
                  channelf_board board, channelf_region region, uint32_t audio_rate)
{
    if (!mem || !bios || bios_len != CHANNELF_BIOS_SIZE || !rom || !rom_fits(board, rom_len))
        return -1;
    memset(m, 0, sizeof *m);
    m->board = board;
    m->region = region;
    if (region == CHANNELF_PAL) {
        m->hz_num = 2000000u;
        m->hz_den = 1u;
        m->fps = 50u;
    } else {
        m->hz_num = 3579545u;
        m->hz_den = 2u;
        m->fps = 60u;
    }
    m->mem = mem;
    m->rom = rom;
    m->rom_len = rom_len;
    memset(mem, 0xFF, CHANNELF_MEM_SIZE);
    memcpy(mem, bios, CHANNELF_BIOS_SIZE);
    if (board == CHANNELF_BOARD_MULTI)
        map_bank(m);
    else
        memcpy(mem + CHANNELF_CART_BASE, rom, rom_len);
    if (channelf_board_has_3853(board))
        memset(mem + CHANNELF_RAM_BASE, 0, CHANNELF_RAM_SIZE);
    f3853_reset(&m->smi);
    channelf_2102_reset(&m->bitram);
    memset(m->bitram.bits, 0, sizeof m->bitram.bits);
    channelf_video_reset(&m->video);
    channelf_tone_init(&m->tone, m->hz_num, m->hz_den, audio_rate);
    m->bus.opaque = m;
    m->bus.port_in = bus_in;
    m->bus.port_out = bus_out;
    m->bus.vector = bus_vector;
    m->ints.opaque = m;
    m->ints.request = ints_request;
    m->ints.ack = ints_ack;
    return 0;
}

uint64_t channelf_frame_start(const channelf *m, uint64_t k)
{
    return rl_muladddiv64(k, m->hz_num, m->hz_den * m->fps - 1u, m->hz_den * m->fps);
}

void channelf_catch_up(channelf *m, uint64_t now)
{
    if (now <= m->now)
        return;
    m->now = now;
    while (channelf_frame_start(m, m->frames + 1u) <= now)
        m->frames++;
    f3853_catch_up(&m->smi, now);
    channelf_tone_catch_up(&m->tone, now);
}

uint64_t channelf_next_event(const channelf *m)
{
    uint64_t next = channelf_frame_start(m, m->frames + 1u);
    if (channelf_board_has_3853(m->board)) {
        uint64_t t = f3853_next_event(&m->smi);
        if (t < next)
            next = t;
    }
    return next;
}

bool channelf_is_device(const channelf *m, uint16_t addr)
{
    return !(channelf_board_has_3853(m->board) && addr >= CHANNELF_RAM_BASE &&
             addr < CHANNELF_RAM_BASE + CHANNELF_RAM_SIZE);
}

uint8_t channelf_mem_read(const channelf *m, uint16_t addr) { return m->mem[addr]; }

void channelf_mem_write(channelf *m, uint16_t addr, uint8_t value, uint64_t now)
{
    channelf_catch_up(m, now);
    if (!channelf_is_device(m, addr)) {
        m->mem[addr] = value;
        return;
    }
    if (m->board == CHANNELF_BOARD_MULTI && addr == CHANNELF_BANK_ADDR) {
        m->bank = value;
        map_bank(m);
    }
}

static uint8_t pins_read(uint8_t latch, uint8_t pressed) { return (uint8_t)~(latch | pressed); }

uint8_t channelf_port_in(channelf *m, uint8_t port, uint64_t now)
{
    channelf_catch_up(m, now);
    bool sticks = !(m->p0 & 0x40u);
    switch (port) {
    case 0:
        return pins_read(m->p0, (uint8_t)(m->buttons & 0x0Fu));
    case 1:
        return pins_read(m->p1, sticks ? m->right : 0);
    case 4:
        return pins_read(m->p4, sticks ? m->left : 0);
    case 5:
        return pins_read(m->p5, 0);
    default:
        break;
    }
    if (channelf_board_has_3853(m->board) && port >= 0x0Cu && port <= 0x0Fu)
        return f3853_read(&m->smi, now, (uint8_t)(port - 0x0Cu));
    uint8_t ram = channelf_board_2102_port(m->board);
    if (ram && (port == ram || port == ram + 1u))
        return channelf_2102_read(&m->bitram, (uint8_t)(port - ram));
    return 0;
}

void channelf_port_out(channelf *m, uint8_t port, uint8_t value, uint64_t now)
{
    channelf_catch_up(m, now);
    switch (port) {
    case 0:
        if ((value & 0x20u) && !(m->p0 & 0x20u))
            channelf_video_strobe(&m->video, m->p1, m->p4, m->p5);
        m->p0 = value;
        return;
    case 1:
        m->p1 = value;
        return;
    case 4:
        m->p4 = value;
        return;
    case 5:
        m->p5 = value;
        channelf_tone_write(&m->tone, now, value);
        return;
    default:
        break;
    }
    if (channelf_board_has_3853(m->board) && port >= 0x0Cu && port <= 0x0Fu) {
        f3853_write(&m->smi, now, (uint8_t)(port - 0x0Cu), value);
        return;
    }
    uint8_t ram = channelf_board_2102_port(m->board);
    if (ram && (port == ram || port == ram + 1u))
        channelf_2102_write(&m->bitram, (uint8_t)(port - ram), value);
}

void channelf_set_input(channelf *m, uint64_t now, uint8_t buttons, uint8_t right, uint8_t left)
{
    channelf_catch_up(m, now);
    m->buttons = (uint8_t)(buttons & 0x0Fu);
    m->right = right;
    m->left = left;
}

bool channelf_int_req(const channelf *m) { return channelf_board_has_3853(m->board) && f3853_int_req(&m->smi); }

const rl_f8_bus *channelf_bus(const channelf *m) { return &m->bus; }

const rl_f8_ints *channelf_ints(const channelf *m) { return &m->ints; }

void channelf_render(const channelf *m, uint32_t *out, uint32_t stride) { channelf_video_render(&m->video, out, stride); }

size_t channelf_audio_take(channelf *m, uint64_t now, int16_t *out, size_t max)
{
    channelf_catch_up(m, now);
    return channelf_tone_take(&m->tone, now, out, max);
}
