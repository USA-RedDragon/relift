/**
 * @file srv_dsp.c
 * @brief DSP service (3dbrew DSP Services and ConvertProcessAddressFromDspDram).
 * The two 64K-word banks are ordinary coherent memory on this host; cache
 * maintenance checks the client's mapping but needs no separate copy.
 */
#include "ctrsvc.h"
#include "services.h"

static ctr_event *semaphore;

static int convert(ctr_call *k)
{
    if (k->r.normal != 1 || k->cmd[1] >= 0x20000)
        return ctr_reply(k, CTR_INVALID_ADDRESS, 1);
    k->cmd[2] = 0x1FF40000u + 2 * k->cmd[1];
    return ctr_reply(k, CTR_OK, 2);
}

static int cache(ctr_call *k)
{
    if (k->r.handle_count != 1 || k->r.handles[0] != &ctr_p.o)
        return ctr_reply(k, CTR_INVALID_HANDLE, 1);
    if (k->r.normal != 2 || !ctr_mem_ok(k->cmd[1], k->cmd[2], false))
        return ctr_reply(k, CTR_INVALID_ADDRESS, 1);
    return ctr_reply(k, CTR_OK, 1);
}

static int get_event(ctr_call *k)
{
    if (!semaphore)
        semaphore = ctr_event_new(CTR_RESET_ONESHOT);
    if (!semaphore)
        return ctr_reply(k, CTR_OUT_OF_MEMORY, 1);
    ctr_obj *obj = &semaphore->o;
    return ctr_reply_handles(k, CTR_OK, 1, &obj, 1);
}

/// coverage:region 3ds/ipc kind=entries prefix=dsp::DSP:
static const ctr_cmd dsp_cmds[] = {
    { 0x000C, "ConvertProcessAddressFromDspDram", convert },
    { 0x0013, "FlushDataCache", cache },
    { 0x0014, "InvalidateDCache", cache },
    { 0x0016, "GetSemaphoreEventHandle", get_event },
};
/// coverage:end

CTR_SERVICE_TABLE(dsp, dsp_cmds)

/// coverage: 3ds/ipc dsp::DSP:*
const ctr_service ctr_srv_dsp = { "dsp::DSP", dsp_handle, dsp_name };
