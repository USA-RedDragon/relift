/**
 * @file gpucaps.c
 * @brief The GPUs the host reported (gpucaps.h).
 */
#include "gpucaps.h"

#include <pthread.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#define NAMES_MAX 8

static char g_names[NAMES_MAX][128];
static uint32_t g_nnames;
static bool g_integrated;
static const char *g_active;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

void rl_gpu_caps_add(const char *name)
{
    if (!name || !*name)
        return;
    pthread_mutex_lock(&g_lock);
    bool have = false;
    for (uint32_t i = 0; i < g_nnames; i++)
        have = have || !strcmp(g_names[i], name);
    if (!have && g_nnames < NAMES_MAX)
        snprintf(g_names[g_nnames++], sizeof g_names[0], "%s", name);
    pthread_mutex_unlock(&g_lock);
}

void rl_gpu_caps_set_integrated(bool integrated)
{
    pthread_mutex_lock(&g_lock);
    g_integrated = integrated;
    pthread_mutex_unlock(&g_lock);
}

void rl_gpu_caps_set_active(const char *name)
{
    __atomic_store_n(&g_active, name, __ATOMIC_RELEASE);
}

const char *rl_gpu_active_name(void)
{
    const char *name = __atomic_load_n(&g_active, __ATOMIC_ACQUIRE);
    return name ? name : "";
}

void rl_gpu_caps_reset(void)
{
    pthread_mutex_lock(&g_lock);
    g_nnames = 0;
    g_integrated = false;
    pthread_mutex_unlock(&g_lock);
}

uint32_t rl_gpu_names(char (*out)[128], uint32_t max)
{
    pthread_mutex_lock(&g_lock);
    uint32_t n = g_nnames;
    for (uint32_t i = 0; i < n && i < max; i++)
        memcpy(out[i], g_names[i], sizeof g_names[i]);
    pthread_mutex_unlock(&g_lock);
    return n;
}

bool rl_gpu_integrated(void)
{
    if (getenv("RELIFT_TEST_INTEGRATED_GPU"))
        return true;
    pthread_mutex_lock(&g_lock);
    bool v = g_integrated;
    pthread_mutex_unlock(&g_lock);
    return v;
}
