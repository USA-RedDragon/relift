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
bool md_declare_pads(void);
void md_poll_pads(md_machine *m, md_accessories *accessories, uint64_t frame);

#endif
