/** @file UserService.h
 *  @brief The libSceUserService functions relift's PS4 host calls.
 */
#ifndef RELIFT_PS4_ORBIS_USERSERVICE_H
#define RELIFT_PS4_ORBIS_USERSERVICE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int32_t sceUserServiceInitialize(const void *params);
int32_t sceUserServiceGetInitialUser(int32_t *user);

#ifdef __cplusplus
}
#endif

#endif
