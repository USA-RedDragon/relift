#include "orbis_int.h"
#include "hle_handlers.h"

uint64_t h_sceAppContentInitialize(rl_orbis_call *k)
{
    rl_orbis_stop_import_args(k->a, "orbis-app-content", "sceAppContentInitialize", "PS5 initialization record is not verified");
}

uint64_t h_sceAppContentAppParamGetInt(rl_orbis_call *k)
{
    rl_orbis_stop_import_args(k->a, "orbis-app-content", "sceAppContentAppParamGetInt", "PS5 metadata selector mapping is not verified");
}
