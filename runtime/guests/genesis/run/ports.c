#include "genesismain.h"
#include <relift/mouse.h>
#include <relift/ports.h>

extern const rl_port_decl md_ports[];
extern const uint32_t md_ports_count;

void md_poll_pads(md_machine *m, md_accessories *accessories, uint64_t frame)
{
    rl_ports_script_frame(frame);
    rl_input_snapshot snapshot;
    if (rl_mouse_hid_requested(NULL)) {
        rl_input_hid_source source;
        rl_mouse_hid_state mouse;
        rl_input_hid_prepare(&source);
        if (!rl_input_hid_snapshot(&source, true, &snapshot, &mouse)) {
            rl_input_sample(&snapshot);
            snapshot.pointer.dx = snapshot.pointer.dy = 0;
        }
    } else {
        rl_input_sample(&snapshot);
    }
    uint16_t players[RL_INPUT_PADS];
    md_read_pads(&snapshot, players);
    if (frame == 0)
        md_accessories_power_on_pads(&m->io, players);
    md_accessories_sample(accessories, &m->io, &snapshot, players);
}

void md_read_pads(const rl_input_snapshot *snapshot, uint16_t players[RL_INPUT_PADS])
{
    for (unsigned i = 0; i < RL_INPUT_PADS; i++)
        players[i] = 0;
    for (unsigned i = 0; i < md_ports_count && i < 2; i++) {
        for (unsigned b = 0; b < md_ports[i].count; b++)
            if (rl_ports_eval(rl_ports_find(md_ports[i].id, md_ports[i].controls[b].id), snapshot) > 0.5f)
                players[i] |= (uint16_t)(1u << b);
    }
    if (md_ports_count >= 2) {
        rl_input_snapshot extra = {0};
        for (unsigned i = 2; i < RL_INPUT_PADS; i++) {
            if (!snapshot->pads[i].connected)
                continue;
            extra.pads[1] = snapshot->pads[i];
            for (unsigned b = 0; b < md_ports[1].count; b++)
                if (rl_ports_eval(rl_ports_find(md_ports[1].id, md_ports[1].controls[b].id), &extra) > 0.5f)
                    players[i] |= (uint16_t)(1u << b);
        }
    }
}
