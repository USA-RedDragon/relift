/**
 * @file services.c
 * @brief The list of host services srv: hands out.
 */
#include "services.h"

static const ctr_service *const ctr_services_list[] = {
    &ctr_srv_port,
    &ctr_srv_gsp_gpu,
    &ctr_srv_gsp_lcd,
};

void ctr_services_install(void)
{
    ctr_p.services = ctr_services_list;
    ctr_p.service_count = (uint32_t)(sizeof ctr_services_list / sizeof ctr_services_list[0]);
}
