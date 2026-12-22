/** @file srv_nfp.c
 * @brief The nfp:user virtual reader for relift synthetic tags.
 */
#include "core.h"
#include "hos.h"
#include "hos_fs.h"
#include "nfc.h"
#include "services.h"

#include <relift/settings.h>

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#define DEVICE_NOT_FOUND RL_MAKE_RESULT(115, 64)
#define WRONG_STATE RL_MAKE_RESULT(115, 73)
#define AREA_NEEDS_CREATE RL_MAKE_RESULT(115, 128)
#define WRONG_ACCESS_ID RL_MAKE_RESULT(115, 152)
#define AREA_EXISTS RL_MAKE_RESULT(115, 168)
#define AREA_IO_ERROR RL_MAKE_RESULT(115, 200)

enum { DEV_INIT, DEV_SEARCHING, DEV_FOUND, DEV_REMOVED, DEV_MOUNTED, DEV_UNAVAILABLE };

typedef struct nfp_user {
    struct nfp_user *next;
    hos_revent *events[3];
    bool ready, area_exists, area_open;
    uint32_t state, area_id;
    rl_nfc_tag tag;
    uint8_t area[RL_NFC_AREA_SIZE];
} nfp_user;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static nfp_user *users;
static bool present;
static rl_nfc_tag held;

static void signal_event(nfp_user *u, unsigned i)
{
    if (u->events[i])
        rl_hos_event_signal(u->events[i]);
}

static void found(nfp_user *u)
{
    u->tag = held;
    u->state = DEV_FOUND;
    signal_event(u, 0);
}

static void changed(const rl_nfc_tag *tag)
{
    pthread_mutex_lock(&lock);
    present = tag != NULL;
    if (tag)
        held = *tag;
    for (nfp_user *u = users; u; u = u->next) {
        if (tag && u->state == DEV_SEARCHING)
            found(u);
        if (!tag && (u->state == DEV_FOUND || u->state == DEV_MOUNTED)) {
            u->state = DEV_REMOVED;
            u->area_open = false;
            signal_event(u, 1);
        }
    }
    pthread_mutex_unlock(&lock);
}

static rl_result copy_event(rl_ipc_req *r, nfp_user *u, unsigned i)
{
    if (!u->events[i]) {
        u->events[i] = rl_hos_event_create();
        if (!u->events[i])
            return KR_OUT_OF_RESOURCE;
        if (i == 2 || (i == 0 && (u->state == DEV_FOUND || u->state == DEV_MOUNTED)) ||
            (i == 1 && u->state == DEV_REMOVED))
            signal_event(u, i);
    }
    return rl_ipc_push_copy(r, &u->events[i]->obj);
}

static void clear_tag_events(nfp_user *u)
{
    for (unsigned i = 0; i < 2; i++)
        if (u->events[i])
            rl_hos_event_clear(u->events[i]);
}

static rl_result put32(rl_ipc_req *r, uint32_t value)
{
    *(uint32_t *)rl_ipc_out(r, sizeof value) = value;
    return KR_SUCCESS;
}

static rl_result put_struct(rl_ipc_req *r, const void *data, size_t size)
{
    rl_ipc_buf b = rl_ipc_auto_out(r, 0);
    if (b.size < size)
        return SF_RESULT_INVALID_HEADER;
    return rl_ipc_buf_write(&b, data, size) ? KR_SUCCESS : KR_INVALID_ADDRESS;
}

static rl_result user_list_devices(rl_ipc_req *r, const nfp_user *u)
{
    rl_ipc_buf b = rl_ipc_auto_out(r, 0);
    const uint64_t handle = 0;
    if (!u->ready || b.size < sizeof handle)
        return put32(r, 0);
    if (!rl_ipc_buf_write(&b, &handle, sizeof handle))
        return KR_INVALID_ADDRESS;
    return put32(r, 1);
}

static rl_result info(rl_ipc_req *r, nfp_user *u)
{
    uint8_t data[0x100] = { 0 };
    if (r->cmd == 13) {
        if (u->state != DEV_FOUND && u->state != DEV_MOUNTED)
            return WRONG_STATE;
        memcpy(data, u->tag.uid, sizeof u->tag.uid);
        data[10] = sizeof u->tag.uid;
        data[0x20] = 1;
        data[0x24] = 2;
        return put_struct(r, data, 0x58);
    }
    if (u->state != DEV_MOUNTED)
        return WRONG_STATE;
    if (r->cmd == 14) {
        data[0x58] = 0xd0;
        data[0x59] = 0x07;
        data[0x5a] = data[0x5b] = 1;
        memcpy(data + 0x5c, u->tag.name, sizeof u->tag.name);
        return put_struct(r, data, sizeof data);
    }
    if (r->cmd == 15) {
        data[0] = 0xd0;
        data[1] = 0x07;
        data[2] = data[3] = 1;
        data[8] = RL_NFC_AREA_SIZE;
    } else {
        memcpy(data, u->tag.model, sizeof u->tag.model);
    }
    return put_struct(r, data, 0x40);
}

static rl_result area_command(rl_ipc_req *r, nfp_user *u)
{
    if (u->state != DEV_MOUNTED)
        return WRONG_STATE;
    uint32_t id;
    uint8_t raw[12];
    if (r->cmd == 7 || r->cmd == 12 || r->cmd == 24) {
        if (!rl_srv_in(r, raw, sizeof raw))
            return SF_RESULT_INVALID_HEADER;
        memcpy(&id, raw + 8, sizeof id);
    } else {
        id = u->area_id;
    }
    switch (r->cmd) {
    case 7:
        u->area_open = u->area_exists && u->area_id == id;
        return !u->area_exists ? AREA_NEEDS_CREATE : u->area_open ? KR_SUCCESS : WRONG_ACCESS_ID;
    case 8: {
        if (!u->area_open)
            return WRONG_STATE;
        rl_ipc_buf out = rl_ipc_auto_out(r, 0);
        if (!out.size)
            return SF_RESULT_INVALID_HEADER;
        size_t n = out.size < sizeof u->area ? out.size : sizeof u->area;
        return rl_ipc_buf_write(&out, u->area, n) ? put32(r, (uint32_t)n) : KR_INVALID_ADDRESS;
    }
    case 10:
        if (!u->area_exists)
            return KR_SUCCESS;
        return rl_nfc_area_save(rl_hos_fs_save_dir(), u->tag.uid, u->area_id, u->area) ? KR_SUCCESS : AREA_IO_ERROR;
    case 22:
        return put32(r, sizeof u->area);
    default:
        break;
    }
    if (r->cmd == 9 && !u->area_open)
        return WRONG_STATE;
    if (r->cmd == 12 && u->area_exists)
        return AREA_EXISTS;
    uint8_t data[RL_NFC_AREA_SIZE] = { 0 };
    rl_ipc_buf in = rl_ipc_auto_in(r, 0);
    if (!in.size || in.size > sizeof data)
        return SF_RESULT_INVALID_HEADER;
    if (!rl_ipc_buf_read(&in, data, in.size))
        return KR_INVALID_ADDRESS;
    if (r->cmd != 9 && !rl_nfc_area_save(rl_hos_fs_save_dir(), u->tag.uid, id, data))
        return AREA_IO_ERROR;
    memcpy(u->area, data, sizeof data);
    u->area_exists = u->area_open = true;
    u->area_id = id;
    return KR_SUCCESS;
}

static rl_result dispatch(rl_ipc_req *r, nfp_user *u)
{
    switch (r->cmd) {
    case 0:
    case 1:
        u->ready = r->cmd == 0;
        u->state = DEV_INIT;
        u->area_open = u->area_exists = false;
        clear_tag_events(u);
        return KR_SUCCESS;
    case 2:
        return user_list_devices(r, u);
    case 19:
        return put32(r, u->ready ? 1 : 0);
    case 23:
        return copy_event(r, u, 2);
    default:
        break;
    }
    uint64_t handle;
    if (!rl_srv_in(r, &handle, sizeof handle) || handle != 0)
        return DEVICE_NOT_FOUND;
    if (r->cmd == 20)
        return put32(r, u->ready ? u->state : DEV_UNAVAILABLE);
    if (!u->ready)
        return WRONG_STATE;
    switch (r->cmd) {
    case 3:
        if (u->state == DEV_MOUNTED)
            return WRONG_STATE;
        u->state = DEV_SEARCHING;
        clear_tag_events(u);
        if (present)
            found(u);
        return KR_SUCCESS;
    case 4:
        if (u->state == DEV_FOUND || u->state == DEV_MOUNTED)
            signal_event(u, 1);
        u->state = DEV_INIT;
        u->area_open = false;
        return KR_SUCCESS;
    case 5:
        if (u->state != DEV_FOUND)
            return WRONG_STATE;
        u->state = DEV_MOUNTED;
        u->area_open = false;
        u->area_exists = rl_nfc_area_load(rl_hos_fs_save_dir(), u->tag.uid, &u->area_id, u->area);
        return KR_SUCCESS;
    case 6:
        if (u->state != DEV_MOUNTED)
            return WRONG_STATE;
        u->state = DEV_FOUND;
        u->area_open = false;
        return KR_SUCCESS;
    case 13: case 14: case 15: case 16:
        return info(r, u);
    case 17: case 18:
        return copy_event(r, u, r->cmd - 17);
    case 21:
        return put32(r, 0);
    default:
        return area_command(r, u);
    }
}

static rl_result user_command(rl_ipc_req *r)
{
    pthread_mutex_lock(&lock);
    rl_result rc = dispatch(r, r->self->state);
    pthread_mutex_unlock(&lock);
    return rc;
}

/* coverage:region switch/ipc kind=entries prefix=nfp:user:IUser: */
static const rl_ipc_cmd user_cmds[] = {
    { 0, "Initialize", user_command },
    { 1, "Finalize", user_command },
    { 2, "ListDevices", user_command },
    { 3, "StartDetection", user_command },
    { 4, "StopDetection", user_command },
    { 5, "Mount", user_command },
    { 6, "Unmount", user_command },
    { 7, "OpenApplicationArea", user_command },
    { 8, "GetApplicationArea", user_command },
    { 9, "SetApplicationArea", user_command },
    { 10, "Flush", user_command },
    { 12, "CreateApplicationArea", user_command },
    { 13, "GetTagInfo", user_command },
    { 14, "GetRegisterInfo", user_command },
    { 15, "GetCommonInfo", user_command },
    { 16, "GetModelInfo", user_command },
    { 17, "AttachActivateEvent", user_command },
    { 18, "AttachDeactivateEvent", user_command },
    { 19, "GetState", user_command },
    { 20, "GetDeviceState", user_command },
    { 21, "GetNpadId", user_command },
    { 22, "GetApplicationAreaSize", user_command },
    { 23, "AttachAvailabilityChangeEvent", user_command },
    { 24, "RecreateApplicationArea", user_command },
};
/* coverage:end */

static void user_destroy(void *state)
{
    nfp_user *u = state;
    pthread_mutex_lock(&lock);
    nfp_user **p = &users;
    while (*p != u)
        p = &(*p)->next;
    *p = u->next;
    pthread_mutex_unlock(&lock);
    for (unsigned i = 0; i < 3; i++)
        if (u->events[i])
            hos_kobj_unref(&u->events[i]->obj);
    free(u);
}

static const rl_ipc_class user_class = { "nn::nfc::detail::IUser", user_cmds, sizeof user_cmds / sizeof user_cmds[0], 0,
                                         user_destroy };

static rl_result create_user_interface(rl_ipc_req *r)
{
    nfp_user *u = calloc(1, sizeof *u);
    if (!u)
        return KR_OUT_OF_RESOURCE;
    rl_ipc_object *o = rl_srv_object(&user_class, u);
    if (!o) {
        free(u);
        return KR_OUT_OF_RESOURCE;
    }
    pthread_mutex_lock(&lock);
    u->next = users;
    users = u;
    pthread_mutex_unlock(&lock);
    return rl_ipc_push_object(r, o);
}

/* coverage:region switch/ipc kind=entries prefix=nfp:user: */
static const rl_ipc_cmd manager_cmds[] = {
    { 0, "CreateUserInterface", create_user_interface },
};
/* coverage:end */

static const rl_ipc_class manager_class = { "nn::nfc::detail::IUserManager", manager_cmds,
                                            sizeof manager_cmds / sizeof manager_cmds[0], 0, NULL };

static rl_ipc_object *manager_factory(void) { return rl_srv_object(&manager_class, NULL); }

void rl_srv_install_nfp(void)
{
    rl_nfc_watch(changed);
    const char *tag = rl_setting_str("nfc.tag");
    if (*tag && !rl_nfc_tap(tag))
        rl_log(RL_LOG_WARN, "nfp", "could not load the synthetic NFC fixture");
    rl_ipc_register_service("nfp:user", manager_factory);
}
