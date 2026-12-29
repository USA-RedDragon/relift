#include "orbis_int.h"
#include "hle_handlers.h"

#include <stdatomic.h>

#define COMMON_DIALOG_ALREADY_INITIALIZED UINT32_C(0x80b80002)
#define IME_DIALOG_NOT_IN_USE UINT32_C(0x80bc0107)
#define IME_DIALOG_NULL_ARGUMENT UINT32_C(0x80bc0031)
#define IME_DIALOG_NONZERO_RESERVED UINT32_C(0x80bc0032)

static atomic_bool g_common_initialized;
static atomic_bool g_signin_initialized;
static atomic_bool g_web_browser_initialized;

void rl_orbis_dialogs_reset(void)
{
    atomic_store(&g_common_initialized, false);
    atomic_store(&g_signin_initialized, false);
    atomic_store(&g_web_browser_initialized, false);
}

uint64_t h_sceSigninDialogInitialize(rl_orbis_call *k)
{
    if (k->a[0])
        rl_orbis_stop_import_args(k->a, "orbis-signin", "sceSigninDialogInitialize", "unverified dialog options");
    return atomic_exchange(&g_signin_initialized, true) ? UINT32_C(0x81350002) : 0;
}

uint64_t h_sceSigninDialogTerminate(rl_orbis_call *k)
{
    (void)k;
    return atomic_exchange(&g_signin_initialized, false) ? 0 : UINT32_C(0x81350001);
}

uint64_t h_sceSigninDialogUpdateStatus(rl_orbis_call *k)
{
    (void)k;
    return atomic_load(&g_signin_initialized);
}

uint64_t h_sceWebBrowserDialogInitialize(rl_orbis_call *k)
{
    (void)k;
    return atomic_exchange(&g_web_browser_initialized, true) ? UINT32_C(0x80b80004) : 0;
}

uint64_t h_sceWebBrowserDialogOpen(rl_orbis_call *k)
{
    if (atomic_load(&g_web_browser_initialized) && !k->a[0])
        return UINT32_C(0x80b8000d);
    rl_orbis_stop_import_args(k->a, "orbis-web-browser", "sceWebBrowserDialogOpen", "only initialized Open(NULL) is verified");
}

uint64_t h_sceCommonDialogInitialize(rl_orbis_call *k)
{
    (void)k;
    return atomic_exchange(&g_common_initialized, true) ? COMMON_DIALOG_ALREADY_INITIALIZED : 0;
}

uint64_t h_sceImeDialogGetStatus(rl_orbis_call *k)
{
    (void)k;
    return 0;
}

uint64_t h_sceImeDialogTerm(rl_orbis_call *k)
{
    (void)k;
    return IME_DIALOG_NOT_IN_USE;
}

uint64_t h_sceImeDialogGetResult(rl_orbis_call *k)
{
    if (!k->a[0])
        return IME_DIALOG_NULL_ARGUMENT;
    uint8_t record[16];
    if (!rl_orbis_guest_accessible(k->a[0], sizeof record, RL_VM_R) || !rl_orbis_read(k->a[0], record, sizeof record))
        rl_orbis_stop("orbis-ime-dialog", "sceImeDialogGetResult: unreadable result record");
    for (size_t i = 4; i < sizeof record; i++)
        if (record[i])
            return IME_DIALOG_NONZERO_RESERVED;
    return IME_DIALOG_NOT_IN_USE;
}

uint64_t h_sceImeDialogInit(rl_orbis_call *k)
{
    if (!k->a[0])
        return IME_DIALOG_NULL_ARGUMENT;
    rl_orbis_stop("orbis-ime-dialog", "sceImeDialogInit: Orbis has no text-entry window integration");
}
