/**
 * @file services.h
 * @brief The host services srv: hands out (services.c's list).
 */
#ifndef RELIFT_3DS_SERVICES_H
#define RELIFT_3DS_SERVICES_H

#include "ctr.h"

extern const ctr_service ctr_srv_dsp;
extern const ctr_service ctr_srv_csnd;
extern const ctr_service ctr_srv_mic;
bool ctr_mic_attach(ctr_session *s);
void ctr_mic_tick(uint64_t ticks);
void ctr_mic_close(void);
void ctr_csnd_tick(uint64_t ticks);
void ctr_csnd_close(void);
extern const ctr_service ctr_srv_gsp_gpu;
extern const ctr_service ctr_srv_gsp_lcd;
extern const ctr_service ctr_srv_y2r_u;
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
extern const ctr_service ctr_srv_boss_u;
extern const ctr_service ctr_srv_boss_p;
extern const ctr_service ctr_srv_ssl_c;
extern const ctr_service ctr_srv_uds;
extern const ctr_service ctr_srv_soc_u;
extern const ctr_service ctr_srv_http_c;
extern const ctr_service ctr_srv_hid_user;
extern const ctr_service ctr_srv_hid_spvr;
extern const ctr_service ctr_srv_irrst;
extern const ctr_service ctr_srv_iruser;
extern const ctr_service ctr_srv_iru;
typedef struct ctr_ir_lines {
    uint8_t gpio, io_state, ier;
} ctr_ir_lines;
const ctr_ir_lines *ctr_ir_state(void);
bool ctr_ir_attach(ctr_session *s);
void ctr_ir_tick(uint64_t now);
extern const ctr_service ctr_srv_fs_user;
extern const ctr_service ctr_srv_cam_u;
extern const ctr_service ctr_srv_mvd_std;
int ctr_mvd_open(ctr_thread *t, uint32_t *cmd);

/**
 * @brief Writes APT's shared font block for a block at guest address addr: the 0x80-byte header, then the font
 * (the user's, when ctr_shared_font_use gave one, else relift's system font) with the CFNU magic and its pointers
 * relocated to addr + 0x80.
 */
void ctr_shared_font_fill(uint8_t *block, uint32_t addr);

/** @brief Serves @p font (the user's, kept by the caller) through GetSharedFont, or relift's own for NULL. */
void ctr_shared_font_use(const rl_3ds_font *font);

#endif
