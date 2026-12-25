#include "input.h"

#include <stddef.h>

static void settle(rl_a8_machine *m, uint64_t cycle)
{
    rl_a8_sio_catch_up(&m->sio, cycle);
    rl_pokey_catch_up(&m->pokey[0], cycle);
}

void rl_a8_key(rl_a8_machine *m, uint64_t cycle, uint8_t code, bool down)
{
/// coverage: a8/input keyboard.matrix
    settle(m, cycle);
    m->keys[code & 0x3Fu] = down;
}

void rl_a8_modifiers(rl_a8_machine *m, uint64_t cycle, bool shift, bool control)
{
/// coverage: a8/input keyboard.shift keyboard.control
    settle(m, cycle);
    m->shift = shift;
    m->control = control;
}

void rl_a8_break(rl_a8_machine *m, uint64_t cycle, bool down)
{
/// coverage: a8/input keyboard.break
    settle(m, cycle);
    m->brk = down;
}

void rl_a8_console(rl_a8_machine *m, uint64_t cycle, uint8_t keys)
{
/// coverage: a8/input console.start console.select console.option
    rl_gtia_set_consol(&m->gtia, cycle, (uint8_t)(keys & 7u));
}

void rl_a8_joystick(rl_a8_machine *m, uint64_t cycle, unsigned port, uint8_t dirs, bool button)
{
/// coverage: a8/input joystick.12 joystick.34 joystick.trigger
    if (port >= 4)
        return;
    m->stick[port] = (uint8_t)(dirs & 0x0Fu);
    m->trigger[port] = button;
    rl_a8_update_inputs(m, cycle);
}

void rl_a8_paddle(rl_a8_machine *m, unsigned index, uint8_t count)
{
/// coverage: a8/input paddle.pot
    if (index < 8)
        m->pot[index] = count > RL_POKEY_POT_OPEN ? RL_POKEY_POT_OPEN : count;
}

void rl_a8_paddle_button(rl_a8_machine *m, uint64_t cycle, unsigned index, bool down)
{
/// coverage: a8/input paddle.button
    if (index >= 8)
        return;
    if (down)
        m->paddle_buttons |= (uint8_t)(1u << index);
    else
        m->paddle_buttons &= (uint8_t)~(1u << index);
    rl_a8_update_inputs(m, cycle);
}

typedef struct key_map {
    char ch;
    uint8_t code;
    bool shift;
} key_map;

static const key_map keys[] = {
    { 'A', 0x3F, false }, { 'B', 0x15, false }, { 'C', 0x12, false }, { 'D', 0x3A, false }, { 'E', 0x2A, false },
    { 'F', 0x38, false }, { 'G', 0x3D, false }, { 'H', 0x39, false }, { 'I', 0x0D, false }, { 'J', 0x01, false },
    { 'K', 0x05, false }, { 'L', 0x00, false }, { 'M', 0x25, false }, { 'N', 0x23, false }, { 'O', 0x08, false },
    { 'P', 0x0A, false }, { 'Q', 0x2F, false }, { 'R', 0x28, false }, { 'S', 0x3E, false }, { 'T', 0x2D, false },
    { 'U', 0x0B, false }, { 'V', 0x10, false }, { 'W', 0x2E, false }, { 'X', 0x16, false }, { 'Y', 0x2B, false },
    { 'Z', 0x17, false }, { '1', 0x1F, false }, { '2', 0x1E, false }, { '3', 0x1A, false }, { '4', 0x18, false },
    { '5', 0x1D, false }, { '6', 0x1B, false }, { '7', 0x33, false }, { '8', 0x35, false }, { '9', 0x30, false },
    { '0', 0x32, false }, { ' ', 0x21, false }, { ',', 0x20, false }, { '.', 0x22, false }, { '/', 0x26, false },
    { ';', 0x02, false }, { '-', 0x0E, false }, { '=', 0x0F, false }, { '+', 0x06, false }, { '*', 0x07, false },
    { '<', 0x36, false }, { '>', 0x37, false }, { '\n', 0x0C, false }, { '!', 0x1F, true }, { '"', 0x1E, true },
    { '#', 0x1A, true }, { '$', 0x18, true }, { '%', 0x1D, true }, { '&', 0x1B, true }, { '\'', 0x33, true },
    { '@', 0x35, true }, { '(', 0x30, true }, { ')', 0x32, true }, { ':', 0x02, true }, { '?', 0x26, true },
    { '_', 0x0E, true }, { '|', 0x0F, true }, { '\\', 0x06, true }, { '^', 0x07, true }, { '[', 0x20, true },
    { ']', 0x22, true },
};

int rl_a8_key_for_ascii(char ch, bool *shift)
{
    if (ch >= 'a' && ch <= 'z')
        ch = (char)(ch - 'a' + 'A');
    for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++) {
        if (keys[i].ch == ch) {
            if (shift)
                *shift = keys[i].shift;
            return keys[i].code;
        }
    }
    return -1;
}
