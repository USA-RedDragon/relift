/** @file input.c
 * @brief First player on a GameCube pad or a sideways Remote. */
#include <relift/ports.h>
#include <gccore.h>
#include <string.h>
#include <wiiuse/wpad.h>

extern void rl_wii_quit(void);
static const rl_port_decl *first;
static unsigned held;
static const struct binding {
    const char *id;
    unsigned pad, remote;
} bindings[] = {
    {"up", PAD_BUTTON_UP, WPAD_BUTTON_RIGHT}, {"down", PAD_BUTTON_DOWN, WPAD_BUTTON_LEFT},
    {"left", PAD_BUTTON_LEFT, WPAD_BUTTON_UP}, {"right", PAD_BUTTON_RIGHT, WPAD_BUTTON_DOWN},
    {"1", PAD_BUTTON_A, WPAD_BUTTON_2}, {"2", PAD_BUTTON_B, WPAD_BUTTON_1},
    {"pause", PAD_BUTTON_START, WPAD_BUTTON_PLUS}, {"reset", PAD_BUTTON_X, WPAD_BUTTON_MINUS},
    {"a", PAD_BUTTON_A, WPAD_BUTTON_2}, {"b", PAD_BUTTON_B, WPAD_BUTTON_1},
    {"start", PAD_BUTTON_START, WPAD_BUTTON_PLUS}, {"select", PAD_BUTTON_X, WPAD_BUTTON_MINUS},
    {"l", PAD_TRIGGER_L, WPAD_BUTTON_A}, {"r", PAD_TRIGGER_R, WPAD_BUTTON_B},
};
#define BINDINGS (sizeof bindings / sizeof *bindings)

bool rl_ports_declare(const rl_port_decl *p, uint32_t count)
{
    for (unsigned i = 0; i < count; i++)
        if (!strcmp(p[i].id, "p1")) {
            first = &p[i];
            return true;
        }
    return false;
}

rl_control_ref rl_ports_find(const char *port, const char *name)
{
    if (first && !strcmp(port, first->id))
        for (unsigned i = 0; i < first->count; i++)
            if (!strcmp(first->controls[i].id, name))
                for (unsigned j = 0; j < BINDINGS; j++)
                    if (!strcmp(bindings[j].id, name))
                        return j;
    return RL_PORT_NONE;
}

float rl_ports_read(rl_control_ref ref) { return ref < BINDINGS && (held & (1u << ref)); }

void rl_ports_script_frame(uint64_t frame)
{
    (void)frame;
    PAD_ScanPads();
    WPAD_ScanPads();
    unsigned pad = PAD_ButtonsHeld(0), remote = WPAD_ButtonsHeld(0);
    held = 0;
    for (unsigned i = 0; i < BINDINGS; i++)
        if ((pad & bindings[i].pad) || (remote & bindings[i].remote))
            held |= 1u << i;
    if ((remote & WPAD_BUTTON_HOME) || (pad & PAD_TRIGGER_Z))
        rl_wii_quit();
}
