/**
 * @file srv_apt.c
 * @brief APT:U, APT:A and APT:S (3dbrew, NS and APT Services): the applet
 * manager as an application sees it while it runs alone in the foreground.
 * The lock mutex, the notification and parameter events, the wakeup
 * parameter the home menu would send when the application starts, the
 * notification queue (empty: no home or power button, no sleep), the
 * transition and shell utilities, the CPU time limit and the close sequence
 * (CloseApplication ends the process with code 0). The home menu, applets
 * and application jumps are not here: their commands stop the program.
 *
 * GetSharedFont serves the shared font the user dumped from their own
 * console when the project names one (game.font, given by
 * ctr_shared_font_use; relift never ships one), else relift's own system
 * font (sysfont.c), the way 3dbrew's System Font page lays the shared block
 * out: a 0x80-byte header (status 2, loaded; the region, 1 for relift's;
 * the font's size), then the
 * font with its magic renamed CFNU and every pointer converted from a file
 * offset to its address, in a block that lives at CTR_SHARED_FONT in the
 * linear region, where a map at address 0 puts it.
 */
#include "ctrsvc.h"
#include "services.h"
#include "sysfont.h"

#include <string.h>

enum {
    APPID_ANY_SYSTEM = 0x100,
    APPID_HOMEMENU = 0x101,
    APPID_ALTERNATE_MENU = 0x103,
    APPID_APPLICATION = 0x300,
    APPLET_POS_APPLICATION = 0,
    APPLET_POS_SYSTEM = 2,
    APTCMD_WAKEUP = 1,
    PARAM_MAX = 0x1000
};

typedef enum {
    APT_NO_APPLICATION = 0,
    APT_OLD_3DS_REGISTERED = 1,
    APT_OLD_3DS_UNREGISTERED = 3,
} apt_running_mode;

#define APT_NO_PARAMETER 0xC8A0CFEFu
#define FONT_BLOCK 0x332000u
#define FONT_HEADER 0x80u

static struct {
    uint64_t boot;
    apt_running_mode running;
    ctr_mutex *lock;
    ctr_event *notify, *resume;
    bool has_param, app_attributes_known;
    uint32_t app_attributes;
    uint8_t capture_post_policy;
    uint32_t sender, dest, command, size;
    uint8_t data[PARAM_MAX];
    uint32_t cpu_limit;
    ctr_memblock *font;
} A;

static const rl_3ds_font *g_user_font;

void ctr_shared_font_use(const rl_3ds_font *font)
{
    g_user_font = font && font->bytes && font->size >= 0x40u && font->size <= FONT_BLOCK - FONT_HEADER ? font : NULL;
}

static void fresh(void)
{
    if (A.boot == ctr_p.boot_ns && A.boot)
        return;
    memset(&A, 0, sizeof A);
    A.boot = ctr_p.boot_ns;
    A.running = APT_OLD_3DS_UNREGISTERED;
}

static int get_lock_handle(ctr_call *k)
{
    if (!A.lock) {
        A.lock = ctr_obj_new(CTR_K_MUTEX, sizeof *A.lock);
        if (!A.lock)
            return ctr_reply(k, CTR_OUT_OF_MEMORY, 1);
    }
    k->cmd[2] = 0;
    k->cmd[3] = 0;
    ctr_obj *o = &A.lock->o;
    return ctr_reply_handles(k, CTR_OK, 3, &o, 1);
}

static int initialize(ctr_call *k)
{
    if (A.running == APT_NO_APPLICATION)
        return ctr_unsupported(k, "Initialize after foreground Finalize");
    if (!A.notify)
        A.notify = ctr_event_new(CTR_RESET_ONESHOT);
    if (!A.resume)
        A.resume = ctr_event_new(CTR_RESET_ONESHOT);
    if (!A.notify || !A.resume)
        return ctr_reply(k, CTR_OUT_OF_MEMORY, 1);
    if (k->cmd[0] == 0x00020080u && k->cmd[1] == APPID_APPLICATION && (k->cmd[2] & 7u) == 0) {
        A.app_attributes = k->cmd[2];
        A.app_attributes_known = true;
    }
    ctr_obj *o[2] = { &A.notify->o, &A.resume->o };
    return ctr_reply_handles(k, CTR_OK, 1, o, 2);
}

static int enable(ctr_call *k)
{
    if ((k->cmd[1] & 7u) != 0 || A.running == APT_NO_APPLICATION)
        return ctr_unsupported(k, "Enable without the foreground application slot (attributes 0x%08x)", k->cmd[1]);
    A.running = APT_OLD_3DS_REGISTERED;
    A.has_param = true;
    A.sender = APPID_HOMEMENU;
    A.dest = APPID_APPLICATION;
    A.command = APTCMD_WAKEUP;
    A.size = 0;
    if (A.resume)
        ctr_event_signal(A.resume);
    return ctr_reply(k, CTR_OK, 1);
}

static int finalize(ctr_call *k)
{
    if (k->cmd[1] != APPID_APPLICATION)
        return ctr_unsupported(k, "Finalize for applet 0x%08x outside the foreground application slot", k->cmd[1]);
    if (A.running == APT_NO_APPLICATION)
        return ctr_reply(k, 0xC880CFFAu, 1);
    A.running = APT_NO_APPLICATION;
    A.app_attributes_known = false;
    A.capture_post_policy = 0;
    A.has_param = false;
    if (A.notify)
        ctr_obj_unref(&A.notify->o);
    if (A.resume)
        ctr_obj_unref(&A.resume->o);
    A.notify = A.resume = NULL;
    return ctr_reply(k, CTR_OK, 1);
}

static int ok(ctr_call *k) { return ctr_reply(k, CTR_OK, 1); }

static bool application_registered(void) { return A.running == APT_OLD_3DS_REGISTERED; }

static int get_applet_man_info(ctr_call *k)
{
    uint32_t pos = k->cmd[1];
    if (pos != APPLET_POS_APPLICATION && pos != APPLET_POS_SYSTEM)
        return ctr_unsupported(k, "AppletManInfo for position 0x%08x outside the launch profile", pos);
    bool app_active = A.running != APT_NO_APPLICATION;
    k->cmd[2] = app_active ? APPLET_POS_APPLICATION : APPLET_POS_SYSTEM;
    k->cmd[3] = pos == APPLET_POS_SYSTEM ? APPID_HOMEMENU : application_registered() ? APPID_APPLICATION : 0;
    k->cmd[4] = APPID_HOMEMENU;
    k->cmd[5] = app_active ? APPID_APPLICATION : APPID_HOMEMENU;
    return ctr_reply(k, CTR_OK, 5);
}

static int count_registered_applet(ctr_call *k)
{
    k->cmd[2] = 1u + application_registered();
    return ctr_reply(k, CTR_OK, 2);
}

static int is_registered(ctr_call *k)
{
    uint32_t app = k->cmd[1];
    k->cmd[2] = app == APPID_ANY_SYSTEM || app == APPID_HOMEMENU || app == APPID_ALTERNATE_MENU ||
                (app == APPID_APPLICATION && application_registered());
    return ctr_reply(k, CTR_OK, 2);
}

/// coverage: 3ds/ipc APT:U:0x0006 APT:U:0x000A
static int foreground_registry_query(ctr_call *k)
{
    if (k->s->service != &ctr_srv_apt_u || k->cmd[0] != ctr_ipc_header(k->r.id, 1, 0) ||
        k->cmd[1] != APPID_APPLICATION)
        return ctr_unsupported(k, "expected a foreground application registry query on APT:U");
    if (!application_registered())
        return ctr_reply(k, 0xC880CFFAu, 1);
    if (k->r.id == 0x0006)
        return ctr_unsupported(k, "registered applet title, media type and load state are not modeled");
    if (!A.app_attributes_known)
        return ctr_unsupported(k, "foreground applet has no recorded Initialize attributes");
    k->cmd[2] = A.app_attributes;
    return ctr_reply(k, CTR_OK, 2);
}

static int get_application_running_mode(ctr_call *k)
{
    k->cmd[2] = A.running + (A.running != APT_NO_APPLICATION && (ctr_p.new_cpu_config & 1u));
    return ctr_reply(k, CTR_OK, 2);
}

static int inquire_notification(ctr_call *k)
{
    k->cmd[2] = 0;
    return ctr_reply(k, CTR_OK, 2);
}

static int parameter(ctr_call *k, bool take)
{
    if (A.running == APT_NO_APPLICATION)
        return ctr_unsupported(k, "parameter request after foreground Finalize");
    uint32_t want = k->cmd[2];
    if (!A.has_param)
        return ctr_reply(k, APT_NO_PARAMETER, 1);
    uint32_t n = A.size < want ? A.size : want;
    k->cmd[2] = A.sender;
    k->cmd[3] = A.command;
    k->cmd[4] = n;
    ctr_obj *none = NULL;
    ctr_reply_handles(k, CTR_OK, 4, &none, 1);
    if (!ctr_reply_static_out(k, 0, A.data, n))
        return ctr_unsupported(k, "a parameter of %u bytes with no receive buffer for it", n);
    if (take)
        A.has_param = false;
    return 0;
}

static int receive_parameter(ctr_call *k) { return parameter(k, true); }
static int glance_parameter(ctr_call *k) { return parameter(k, false); }

static int cancel_parameter(ctr_call *k)
{
    bool had = A.has_param;
    A.has_param = false;
    k->cmd[2] = had;
    return ctr_reply(k, CTR_OK, 2);
}

static int close_application(ctr_call *k)
{
    (void)k;
    rl_log(RL_LOG_INFO, "3ds", "APT: the application closed itself");
    ctr_process_exit(0);
    return 1;
}

static int receive_deliver_arg(ctr_call *k)
{
    uint32_t size = k->cmd[1], hmac = k->cmd[2];
    static const uint8_t zero[0x400];
    k->cmd[2] = 0;
    k->cmd[3] = 0;
    k->cmd[4] = 0;
    ctr_reply(k, CTR_OK, 4);
    if (size > sizeof zero || hmac > sizeof zero)
        return ctr_unsupported(k, "a deliver argument buffer of %u bytes", size);
    ctr_reply_static_out(k, 0, zero, size);
    ctr_reply_static_out(k, 2, zero, hmac);
    return 0;
}

static int applet_utility(ctr_call *k)
{
    uint32_t id = k->cmd[1], out_size = k->cmd[3];
    uint8_t out[0x40] = { 0 };
    switch (id) {
    case 4:
    case 5:
    case 7:
        break;
    case 6:
        out[0] = 1;
        break;
    default:
        return ctr_unsupported(k, "applet utility %u", id);
    }
    if (out_size > sizeof out)
        return ctr_unsupported(k, "applet utility %u with %u output bytes", id, out_size);
    k->cmd[2] = 0;
    ctr_reply(k, CTR_OK, 2);
    ctr_reply_static_out(k, 0, out, out_size);
    return 0;
}

static int set_cpu_time_limit(ctr_call *k)
{
    if (k->cmd[1] != 1)
        return ctr_reply(k, CTR_INVALID_COMBINATION, 1);
    if (k->cmd[2] > 80)
        return ctr_reply(k, CTR_OUT_OF_RANGE, 1);
    A.cpu_limit = k->cmd[2];
    return ctr_reply(k, CTR_OK, 1);
}

static int get_cpu_time_limit(ctr_call *k)
{
    if (k->cmd[1] != 1)
        return ctr_reply(k, CTR_INVALID_COMBINATION, 1);
    k->cmd[2] = A.cpu_limit;
    return ctr_reply(k, CTR_OK, 2);
}

/// coverage: 3ds/ipc APT:U:0x0051
static int get_startup_argument(ctr_call *k)
{
    static const uint8_t absent[0x300];
    if (k->s->service != &ctr_srv_apt_u || k->cmd[0] != 0x00510080u || A.running == APT_NO_APPLICATION)
        return ctr_unsupported(k, "expected a startup argument query on the foreground application");
    uint32_t size = k->cmd[1];
    if (!size || size > sizeof absent || k->cmd[2] > 2)
        return ctr_unsupported(k, "undocumented startup argument size or selector");
    k->cmd[2] = 0;
    ctr_reply(k, CTR_OK, 2);
    if (!ctr_reply_static_out(k, 0, absent, size))
        return ctr_unsupported(k, "startup argument requires a writable static output buffer");
    return 0;
}

/// coverage: 3ds/ipc APT:U:0x0055 APT:U:0x0056
static int capture_post_policy(ctr_call *k)
{
    bool set = k->r.id == 0x0055;
    if (k->s->service != &ctr_srv_apt_u || k->cmd[0] != ctr_ipc_header(k->r.id, set ? 1 : 0, 0) ||
        !application_registered())
        return ctr_unsupported(k, "capture-post policy requires the registered foreground application");
    if (set) {
        uint32_t permission = k->cmd[1];
        if (permission < 1 || permission > 3)
            return ctr_unsupported(k, "undocumented capture-post permission value");
        A.capture_post_policy = (uint8_t)permission;
        return ctr_reply(k, CTR_OK, 1);
    }
    if (!A.capture_post_policy)
        return ctr_unsupported(k, "capture-post permission has not been explicitly written");
    k->cmd[2] = A.capture_post_policy;
    return ctr_reply(k, CTR_OK, 2);
}

static int get_program_id(ctr_call *k)
{
    k->cmd[2] = 0;
    k->cmd[3] = 0;
    return ctr_reply(k, CTR_OK, 3);
}

static int check_new_3ds(ctr_call *k)
{
    k->cmd[2] = ctr_p.profile->model == RL_3DS_MODEL_NEW;
    return ctr_reply(k, CTR_OK, 2);
}

static int is_standard_memory_layout(ctr_call *k)
{
    uint32_t type = ctr_p.profile->appmem_type;
    k->cmd[2] = ctr_p.profile->model == RL_3DS_MODEL_NEW ? type != 7u : type == 0u;
    return ctr_reply(k, CTR_OK, 2);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

void ctr_shared_font_fill(uint8_t *block, uint32_t addr)
{
    const rl_3ds_font *u = g_user_font;
    const uint8_t *bytes = u ? u->bytes : ctr_sysfont;
    uint32_t size = u ? u->size : ctr_sysfont_size;
    const uint32_t *ptrs = u ? u->pointers : ctr_sysfont_pointers;
    uint32_t nptrs = u ? u->pointer_count : ctr_sysfont_pointer_count;
    memset(block, 0, FONT_HEADER);
    put32(block, 2);
    put32(block + 4, u && u->region ? u->region : 1);
    put32(block + 8, size);
    uint8_t *f = block + FONT_HEADER;
    memcpy(f, bytes, size);
    memcpy(f, "CFNU", 4);
    uint32_t base = addr + FONT_HEADER;
    for (uint32_t i = 0; i < nptrs; i++) {
        if (ptrs[i] > size - 4u)
            continue;
        uint8_t *p = f + ptrs[i];
        uint32_t off = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
        if (off)
            put32(p, base + off);
    }
}

static int get_shared_font(ctr_call *k)
{
    if (!A.font) {
        A.font = ctr_memblock_kernel(FONT_BLOCK, CTR_PERM_R, CTR_PERM_R);
        if (!A.font)
            return ctr_reply(k, CTR_OUT_OF_MEMORY, 1);
        A.font->fixed = CTR_SHARED_FONT;
        ctr_shared_font_fill(ctr_memblock_host(A.font), CTR_SHARED_FONT);
    }
    k->cmd[2] = CTR_SHARED_FONT;
    ctr_obj *o = &A.font->o;
    return ctr_reply_handles(k, CTR_OK, 2, &o, 1);
}

/// coverage: 3ds/ipc APT:U:0x0001 APT:U:0x0002 APT:U:0x0003 APT:U:0x0004 APT:U:0x0005 APT:U:0x0008 APT:U:0x0009 APT:U:0x000B APT:U:0x000D APT:U:0x000E APT:U:0x000F APT:U:0x0022 APT:U:0x0027 APT:U:0x0035 APT:U:0x003E APT:U:0x003F APT:U:0x0042 APT:U:0x0043 APT:U:0x0044 APT:U:0x004B APT:U:0x004F APT:U:0x0050 APT:U:0x0058 APT:U:0x0101 APT:U:0x0102 APT:U:0x0103 APT:U:0x0104
static const ctr_cmd apt_cmds[] = {
    { 0x0001, "GetLockHandle", get_lock_handle },
    { 0x0002, "Initialize", initialize },
    { 0x0003, "Enable", enable },
    { 0x0004, "Finalize", finalize },
    { 0x0005, "GetAppletManInfo", get_applet_man_info },
    { 0x0006, "GetAppletInfo", foreground_registry_query },
    { 0x0007, "GetLastSignaledAppletId", NULL },
    { 0x0008, "CountRegisteredApplet", count_registered_applet },
    { 0x0009, "IsRegistered", is_registered },
    { 0x000A, "GetAttribute", foreground_registry_query },
    { 0x000B, "InquireNotification", inquire_notification },
    { 0x000C, "SendParameter", NULL },
    { 0x000D, "ReceiveParameter", receive_parameter },
    { 0x000E, "GlanceParameter", glance_parameter },
    { 0x000F, "CancelParameter", cancel_parameter },
    { 0x0018, "PrepareToStartLibraryApplet", NULL },
    { 0x0019, "PrepareToStartSystemApplet", NULL },
    { 0x001E, "StartLibraryApplet", NULL },
    { 0x001F, "StartSystemApplet", NULL },
    { 0x0022, "PrepareToCloseApplication", ok },
    { 0x0027, "CloseApplication", close_application },
    { 0x002B, "PrepareToJumpToHomeMenu", NULL },
    { 0x002C, "JumpToHomeMenu", NULL },
    { 0x0031, "PrepareToDoApplicationJump", NULL },
    { 0x0032, "DoApplicationJump", NULL },
    { 0x0035, "ReceiveDeliverArg", receive_deliver_arg },
    { 0x003E, "ReplySleepQuery", ok },
    { 0x003F, "ReplySleepNotificationComplete", ok },
    { 0x0040, "SendCaptureBufferInfo", NULL },
    { 0x0042, "SleepSystem", ok },
    { 0x0043, "NotifyToWait", ok },
    { 0x0044, "GetSharedFont", get_shared_font },
    { 0x004B, "AppletUtility", applet_utility },
    { 0x004F, "SetApplicationCpuTimeLimit", set_cpu_time_limit },
    { 0x0050, "GetApplicationCpuTimeLimit", get_cpu_time_limit },
    { 0x0051, "GetStartupArgument", get_startup_argument },
    { 0x0055, "SetScreenCapturePostPermission", capture_post_policy },
    { 0x0056, "GetScreenCapturePostPermission", capture_post_policy },
    { 0x0058, "GetProgramID", get_program_id },
    { 0x0101, "GetTargetPlatform", check_new_3ds },
    { 0x0102, "CheckNew3DS", check_new_3ds },
    { 0x0103, "GetApplicationRunningMode", get_application_running_mode },
    { 0x0104, "IsStandardMemoryLayout", is_standard_memory_layout },
};

static int apt_dispatch(rl_ctx *c, ctr_session *s, uint32_t *cmd)
{
    fresh();
    return ctr_dispatch(c, s, cmd, apt_cmds, sizeof apt_cmds / sizeof apt_cmds[0]);
}

static const char *apt_name(uint32_t id) { return ctr_cmd_name(apt_cmds, sizeof apt_cmds / sizeof apt_cmds[0], id); }

const ctr_service ctr_srv_apt_u = { "APT:U", apt_dispatch, apt_name };
const ctr_service ctr_srv_apt_a = { "APT:A", apt_dispatch, apt_name };
const ctr_service ctr_srv_apt_s = { "APT:S", apt_dispatch, apt_name };
