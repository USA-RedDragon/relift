/**
 * @file ports.h
 * @brief The native input ports of the NES and Famicom: two standard
 * controllers read through relift's input layer into the machine's pads.
 */
#ifndef RELIFT_NES_PORTS_H
#define RELIFT_NES_PORTS_H

#include <relift/ports.h>

#include "machine.h"

/** @brief The ports "pad1" and "pad2"; declare them with rl_ports_declare. */
extern const rl_port_decl rl_nes_ports[];
extern const uint32_t rl_nes_ports_count;

/** @brief Reads both ports and sets the machine's pads. */
void rl_nes_poll_ports(rl_nes_machine *m);

#endif
