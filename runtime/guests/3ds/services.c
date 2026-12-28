/**
 * @file services.c
 * @brief The list of host services srv: hands out.
 */
#include "services.h"

/// coverage: 3ds/ipc srv::* gsp::Gpu:* gsp::Lcd:* APT:U:* APT:A:* cfg:u:* ptm:u:* ndm:u:* ac:u:* boss:U:* ssl:C:* nwm::UDS:* soc:U:* http:C:* hid:USER:* fs:USER:* fs:USER:File:* fs:USER:Directory:*
static const ctr_service *const ctr_services_list[] = {
    &ctr_srv_dsp,
    &ctr_srv_csnd,
    &ctr_srv_mic,
    &ctr_srv_port,
    &ctr_srv_gsp_gpu,
    &ctr_srv_gsp_lcd,
    &ctr_srv_y2r_u,
    &ctr_srv_apt_u,
    &ctr_srv_apt_a,
    &ctr_srv_apt_s,
    &ctr_srv_cfg_u,
    &ctr_srv_cfg_s,
    &ctr_srv_cfg_i,
    &ctr_srv_ptm_u,
    &ctr_srv_ptm_sysm,
    &ctr_srv_ndm_u,
    &ctr_srv_ac_u,
    &ctr_srv_ac_i,
    &ctr_srv_boss_u,
    &ctr_srv_boss_p,
    &ctr_srv_ssl_c,
    &ctr_srv_uds,
    &ctr_srv_soc_u,
    &ctr_srv_http_c,
    &ctr_srv_hid_user,
    &ctr_srv_hid_spvr,
    &ctr_srv_irrst,
    &ctr_srv_iruser,
    &ctr_srv_iru,
    &ctr_srv_fs_user,
    &ctr_srv_cam_u,
};

void ctr_services_install(void)
{
    ctr_p.services = ctr_services_list;
    ctr_p.service_count = (uint32_t)(sizeof ctr_services_list / sizeof ctr_services_list[0]);
}
