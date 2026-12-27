#ifndef RELIFT_ORBIS_APP_CONTENT_RUNNER_H
#define RELIFT_ORBIS_APP_CONTENT_RUNNER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct rl_orbis_app_param {
    uint32_t selector;
    int32_t value;
} rl_orbis_app_param;

/** @brief Copies validated PS5 package rows before guest launch. NULL and zero clear the list. */
bool rl_orbis_app_content_set_params(const rl_orbis_app_param *params, size_t count);

#endif
