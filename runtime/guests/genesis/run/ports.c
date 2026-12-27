#include "genesismain.h"
#include <relift/ports.h>

extern const rl_port_decl md_ports[];
extern const uint32_t md_ports_count;

bool md_declare_pads(void) { return rl_ports_declare(md_ports, md_ports_count); }

void md_poll_pads(md_machine *m, md_accessories *accessories, uint64_t frame)
{
    rl_ports_script_frame(frame);
    rl_input_snapshot snapshot;
    rl_input_sample(&snapshot);
    uint16_t players[RL_INPUT_PADS] = {0};
    for (unsigned i = 0; i < md_ports_count && i < 2; i++) {
        for (unsigned b = 0; b < md_ports[i].count; b++)
            if (rl_ports_eval(rl_ports_find(md_ports[i].id, md_ports[i].controls[b].id), &snapshot) > 0.5f)
                players[i] |= (uint16_t)(1u << b);
    }
    if (md_ports_count >= 2) {
        rl_input_snapshot extra = {0};
        for (unsigned i = 2; i < RL_INPUT_PADS; i++) {
            if (!snapshot.pads[i].connected)
                continue;
            extra.pads[1] = snapshot.pads[i];
            for (unsigned b = 0; b < md_ports[1].count; b++)
                if (rl_ports_eval(rl_ports_find(md_ports[1].id, md_ports[1].controls[b].id), &extra) > 0.5f)
                    players[i] |= (uint16_t)(1u << b);
        }
    }
    md_accessories_sample(accessories, &m->io, &snapshot, players);
}