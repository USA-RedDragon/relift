/**
 * @file services.h
 * @brief The host services srv: hands out (services.c's list).
 */
#ifndef RELIFT_3DS_SERVICES_H
#define RELIFT_3DS_SERVICES_H

#include "ctr.h"

extern const ctr_service ctr_srv_gsp_gpu;
extern const ctr_service ctr_srv_gsp_lcd;
extern const ctr_service ctr_srv_apt_u;
extern const ctr_service ctr_srv_apt_a;
extern const ctr_service ctr_srv_apt_s;
extern const ctr_service ctr_srv_cfg_u;
extern const ctr_service ctr_srv_cfg_s;
extern const ctr_service ctr_srv_cfg_i;
extern const ctr_service ctr_srv_ptm_u;
extern const ctr_service ctr_srv_ptm_sysm;
extern const ctr_service ctr_srv_ndm_u;
extern const ctr_service ctr_srv_ac_u;
extern const ctr_service ctr_srv_ac_i;
extern const ctr_service ctr_srv_hid_user;
extern const ctr_service ctr_srv_fs_user;

/**
 * @brief Writes APT's shared font block for a block at guest address addr: the 0x80-byte header, then relift's
 * system font with the CFNU magic and its pointers relocated to addr + 0x80.
 */
void ctr_shared_font_fill(uint8_t *block, uint32_t addr);

#endif
