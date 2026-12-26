#ifndef RELIFT_ORBIS_USER_SERVICE_H
#define RELIFT_ORBIS_USER_SERVICE_H

#include <stdbool.h>

/** @brief The single local console user, independent of any online account. */
#define RL_ORBIS_LOCAL_USER_ID 1

/** @brief Discards the process's UserService client state. */
void rl_orbis_user_service_reset(void);

/** @brief Whether the process has an active UserService client. */
bool rl_orbis_user_service_initialized(void);

#endif
