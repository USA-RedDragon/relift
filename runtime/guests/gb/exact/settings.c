/**
 * @file settings.c
 * @brief Registration of the Game Boy settings on native hosts.
 */
#include "gbmain.h"
#include "picture_settings.h"

void rl_gb_declare_settings(void)
{
    rl_gb_picture_declare_settings();
}
