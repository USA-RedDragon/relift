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

enum error_dialog_phase { ERROR_DIALOG_COLD, ERROR_DIALOG_IDLE, ERROR_DIALOG_REFUSED, ERROR_DIALOG_CLOSED, ERROR_DIALOG_DONE };
static _Atomic enum error_dialog_phase g_error_dialog;

void rl_orbis_dialogs_reset(void)
{
    atomic_store(&g_common_initialized, false);
    atomic_store(&g_signin_initialized, false);
    atomic_store(&g_web_browser_initialized, false);
    atomic_store(&g_error_dialog, ERROR_DIALOG_COLD);
}

static void error_dialog_advance(const rl_orbis_call *k, const char *api, enum error_dialog_phase from, enum error_dialog_phase to)
{
    if (!atomic_compare_exchange_strong(&g_error_dialog, &from, to))
        rl_orbis_stop_import_args(k->a, "orbis-error-dialog", api, "unverified ErrorDialog lifecycle transition");
}

uint64_t h_sceErrorDialogInitialize(rl_orbis_call *k)
{
    error_dialog_advance(k, "sceErrorDialogInitialize", ERROR_DIALOG_COLD, ERROR_DIALOG_IDLE);
    return 0;
}

uint64_t h_sceErrorDialogOpen(rl_orbis_call *k)
{
    const char *api = "sceErrorDialogOpen";
    uint32_t record[4];
    if (!k->a[0] || !rl_orbis_guest_accessible(k->a[0], sizeof record, RL_VM_R) ||
        !rl_orbis_read(k->a[0], record, sizeof record) || record[0] != sizeof record ||
        record[1] != UINT32_C(0x80020001) || record[2] || record[3])
        rl_orbis_stop_import_args(k->a, "orbis-error-dialog", api, "unverified ErrorDialog open record");
    error_dialog_advance(k, api, ERROR_DIALOG_IDLE, ERROR_DIALOG_REFUSED);
    return UINT32_C(0x80ed0007);
}

uint64_t h_sceErrorDialogGetStatus(rl_orbis_call *k)
{
    const enum error_dialog_phase phase = atomic_load(&g_error_dialog);
    if (phase != ERROR_DIALOG_REFUSED && phase != ERROR_DIALOG_CLOSED)
        rl_orbis_stop_import_args(k->a, "orbis-error-dialog", "sceErrorDialogGetStatus", "unverified ErrorDialog lifecycle state");
    return 1;
}

uint64_t h_sceErrorDialogUpdateStatus(rl_orbis_call *k)
{
    if (atomic_load(&g_error_dialog) != ERROR_DIALOG_REFUSED)
        rl_orbis_stop_import_args(k->a, "orbis-error-dialog", "sceErrorDialogUpdateStatus", "unverified ErrorDialog lifecycle state");
    return 1;
}

uint64_t h_sceErrorDialogClose(rl_orbis_call *k)
{
    error_dialog_advance(k, "sceErrorDialogClose", ERROR_DIALOG_REFUSED, ERROR_DIALOG_CLOSED);
    return 0;
}

uint64_t h_sceErrorDialogTerminate(rl_orbis_call *k)
{
    error_dialog_advance(k, "sceErrorDialogTerminate", ERROR_DIALOG_CLOSED, ERROR_DIALOG_DONE);
    return 0;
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
