/** @file genesismain.h
 * @brief Host entry for a cartridge or a configured expansion.
 */
#ifndef RELIFT_GENESIS_MAIN_H
#define RELIFT_GENESIS_MAIN_H

#include "machine.h"
#include "mdaccessory.h"

int md_main(md_machine_config *cfg, const char *title, const char *id, bool battery, int argc, char **argv);
bool md_console_declare(void);
int md_start(md_machine *m, const md_machine_config *cfg);
void md_picture(const md_vdp *vdp, uint8_t *rgb);
#define MD_DUMP_W (MD_VDP_W + 28u)
#define MD_DUMP_H (MD_VDP_H + 1u)
void md_dump_picture(const md_vdp *vdp, uint8_t *rgb, uint32_t *width, uint32_t *height);
bool md_declare_pads(void);
/** @brief Translate the declared pads into the machine's controller order. */
void md_read_pads(const rl_input_snapshot *snapshot, uint16_t players[RL_INPUT_PADS]);
void md_poll_pads(md_machine *m, md_accessories *accessories, uint64_t frame);

#endif
