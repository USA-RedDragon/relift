#include "genesismain.h"
#include <relift/ports.h>

extern const rl_port_decl md_ports[];
extern const uint32_t md_ports_count;

bool md_declare_pads(void) { return rl_ports_declare(md_ports, md_ports_count); }

void md_poll_pads(md_machine *m, uint64_t frame)
{
    rl_ports_script_frame(frame);
    rl_input_snapshot snapshot;
    rl_input_sample(&snapshot);
    for (unsigned i = 0; i < md_ports_count; i++) {
        uint16_t mask = 0;
        for (unsigned b = 0; b < md_ports[i].count; b++)
            if (rl_ports_eval(rl_ports_find(md_ports[i].id, md_ports[i].controls[b].id), &snapshot) > 0.5f)
                mask |= (uint16_t)(1u << b);
        md_io_set_buttons(&m->io, i, mask);
    }
}