#include "ctrsvc.h"
#include "services.h"

static void close_session(ctr_obj *o)
{
    if (ctr_p.mvd_session != (ctr_session *)o)
        return;
    ctr_p.mvd_session = NULL;
    for (ctr_thread *t = ctr_p.threads; t; t = t->next)
        if (t->mvd_waiting)
            ctr_wake(t, CTR_OK, 0);
}

int ctr_mvd_open(ctr_thread *t, uint32_t *cmd)
{
    ctr_session *s = NULL;
    uint32_t result;
    while (ctr_p.mvd_session && !(cmd[4] & 1u)) {
        t->mvd_waiting = true;
        t->wn = 0;
        t->wdone = false;
        t->warb = NULL;
        ctr_block(t, 0);
        t->mvd_waiting = false;
    }
    if (ctr_p.mvd_session) {
        result = 0xD0401834u;
    } else if (!(s = ctr_session_new(&ctr_srv_mvd_std))) {
        result = CTR_OUT_OF_MEMORY;
    } else {
        s->o.drop = close_session;
        ctr_p.mvd_session = s;
        result = CTR_OK;
    }
    uint32_t handle = 0;
    if (s) {
        result = ctr_handle_add(&s->o, &handle);
        ctr_obj_unref(&s->o);
    }
    cmd[0] = 0x00050042u;
    cmd[1] = result;
    cmd[2] = 0x10u;
    cmd[3] = handle;
    return 0;
}

static int calculate_image_size(ctr_call *k)
{
    if (k->cmd[0] != 0x000400C0u)
        return ctr_ipc_unknown(k->c, k->s, k->cmd[0]);
    uint32_t type = k->cmd[1];
    uint32_t width = k->cmd[2] > 1920 ? 1920 : k->cmd[2];
    uint32_t height = k->cmd[3] > 1920 ? 1920 : k->cmd[3];
    uint32_t bytes;
    switch (type) {
    case 2:
    case 6: bytes = 2; break;
    case 0x1006: bytes = 4; break;
    default: return ctr_unsupported(k, "MVD image type 0x%08x triggers a service break", type);
    }
    k->cmd[2] = width * height * bytes;
    return ctr_reply(k, CTR_OK, 2);
}

/// coverage: 3ds/ipc mvd:STD:0x0004
static const ctr_cmd commands[] = {
    { 0x0004, "CalculateImageSize", calculate_image_size },
};

CTR_SERVICE_TABLE(mvd, commands)
const ctr_service ctr_srv_mvd_std = { "mvd:STD", mvd_handle, mvd_name };
