/**
 * @file sysmods.c
 * @brief The system modules a wut program's start-up and WHB loop call:
 * proc_ui (the foreground loop), nn_ac and nsysnet (a console with no
 * network: sockets exist and drop what they send), vpad (a GamePad lying
 * still with nothing pressed), and coreinit's FSA file calls on the title's
 * /vol/content, read from a host folder.
 *
 * Settings (environment):
 * - RELIFT_WIIU_CONTENT=DIR: the host folder behind /vol/content.
 * - RELIFT_WIIU_FRAMES=N: ProcUIProcessMessages answers EXITING once N
 *   frames have been flipped (GX2SwapScanBuffers), so a headless run ends.
 */
#include "wiiu.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static uint32_t arg(const rl_ctx *c, unsigned n) { return (uint32_t)c->r[3 + n]; }
static void ret(rl_ctx *c, uint32_t v) { c->r[3] = v; }

/* ---- proc_ui ---- */

enum { PROCUI_IN_FOREGROUND = 0, PROCUI_EXITING = 3 };

static struct {
    uint32_t fn, param, prio;
} g_procui_cb[6];

/** @brief ProcUIInit(saveCallback) and ProcUIInitEx(saveCallback, arg). */
static uint64_t procui_init_ex(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    /* The save callback runs when the HOME menu releases the foreground, which never happens here. */
    return c->lr;
}

static uint64_t procui_register_callback(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t t = arg(c, 0);
    if (t < 6) {
        g_procui_cb[t].fn = arg(c, 1);
        g_procui_cb[t].param = arg(c, 2);
        g_procui_cb[t].prio = arg(c, 3);
    }
    return c->lr;
}

/** @brief ProcUIProcessMessages(block): in the foreground until RELIFT_WIIU_FRAMES flips, then exiting. */
static uint64_t procui_process(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    const char *n = getenv("RELIFT_WIIU_FRAMES");
    uint32_t status = PROCUI_IN_FOREGROUND;
    if (n && *n && rl_wiiu_gx2_flips() >= (uint32_t)strtoul(n, NULL, 10))
        status = PROCUI_EXITING;
    ret(c, status);
    return c->lr;
}

static uint64_t returns_void(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return c->lr;
}

static uint64_t returns_zero(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    ret(c, 0);
    return c->lr;
}

/* ---- nsysnet: a console with no network ---- */

static uint32_t g_next_socket = 1;
static uint64_t g_dropped_bytes;

/** @brief socket(domain, type, protocol): a socket of the null network. */
static uint64_t net_socket(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    ret(c, __atomic_fetch_add(&g_next_socket, 1, __ATOMIC_RELAXED));
    return c->lr;
}

/** @brief send and sendto: every byte is sent, to nowhere. */
static uint64_t net_send(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    __atomic_fetch_add(&g_dropped_bytes, arg(c, 2), __ATOMIC_RELAXED);
    ret(c, arg(c, 2));
    return c->lr;
}

/** @brief recv: -1, with socketlasterr answering EWOULDBLOCK (6 in nsysnet's numbering): nothing ever arrives. */
static uint64_t net_recv(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    ret(c, (uint32_t)-1);
    return c->lr;
}

static uint64_t net_lasterr(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    ret(c, 6);
    return c->lr;
}

/** @brief htonl and htons: the identity on a big-endian CPU. */
static uint64_t net_identity(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return c->lr;
}

static uint64_t net_htons(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    ret(c, arg(c, 0) & 0xFFFF);
    return c->lr;
}

/* ---- vpad: a GamePad lying still ---- */

#define VPAD_STATUS_SIZE 0xACu

/** @brief VPADRead(chan, buffers, count, &error): one sample, all zero (no buttons, sticks centred, no motion). */
static uint64_t vpad_read(rl_ctx *c, uint8_t *mem)
{
    uint32_t buf = arg(c, 1), n = arg(c, 2), err = arg(c, 3);
    if (arg(c, 0) != 0 || !buf || !n) {
        if (err)
            rl_wiiu_st32(mem, err, (uint32_t)-2); /* VPAD_READ_INVALID_CONTROLLER */
        ret(c, 0);
        return c->lr;
    }
    memset(mem + buf, 0, VPAD_STATUS_SIZE);
    if (err)
        rl_wiiu_st32(mem, err, 0);
    ret(c, 1);
    return c->lr;
}

/* ---- FSA: /vol/content from a host folder ---- */

#define FS_ERROR_NOT_FOUND ((uint32_t)-0x30017)
#define FS_ERROR_INVALID_FILEHANDLE ((uint32_t)-0x30026)
#define FS_ERROR_ACCESS_ERROR ((uint32_t)-0x3001A)
#define FS_ERROR_MEDIA_NOT_READY ((uint32_t)-0x30040)
#define FS_STAT_FILE 0x01000000u
#define FS_STAT_DIRECTORY 0x80000000u
#define MAX_FILES 64u

static pthread_mutex_t g_fs_lock = PTHREAD_MUTEX_INITIALIZER;
static FILE *g_files[MAX_FILES];

/** @brief The host path of a guest path under /vol/content, or NULL. */
static int host_path(const char *guest, char *out, size_t n)
{
    const char *root = getenv("RELIFT_WIIU_CONTENT");
    static const char prefix[] = "/vol/content";
    if (!root || !*root || strncmp(guest, prefix, sizeof prefix - 1) != 0)
        return -1;
    const char *rest = guest + sizeof prefix - 1;
    if (*rest && *rest != '/')
        return -1;
    if (strstr(rest, "/../") || (strlen(rest) >= 3 && strcmp(rest + strlen(rest) - 3, "/..") == 0))
        return -1;
    return snprintf(out, n, "%s%s", root, rest) < (int)n ? 0 : -1;
}

static void put_stat(uint8_t *mem, uint32_t at, const struct stat *sb)
{
    memset(mem + at, 0, 0x64);
    rl_wiiu_st32(mem, at + 0x00, S_ISDIR(sb->st_mode) ? FS_STAT_DIRECTORY : FS_STAT_FILE);
    rl_wiiu_st32(mem, at + 0x04, 0x444); /* read only for everyone, as a title's content is */
    rl_wiiu_st32(mem, at + 0x10, (uint32_t)sb->st_size);
    rl_wiiu_st32(mem, at + 0x14, (uint32_t)sb->st_size);
}

/** @brief FSAOpenFileEx(client, path, mode, createMode, flags, prealloc, &handle): read modes on /vol/content only. */
static uint64_t fsa_open_file(rl_ctx *c, uint8_t *mem)
{
    const char *path = (const char *)mem + arg(c, 1), *mode = (const char *)mem + arg(c, 2);
    uint32_t out = arg(c, 6);
    char hp[4096];
    if (host_path(path, hp, sizeof hp) != 0) {
        ret(c, FS_ERROR_NOT_FOUND);
        return c->lr;
    }
    if (strcmp(mode, "r") != 0 && strcmp(mode, "rb") != 0) {
        ret(c, FS_ERROR_ACCESS_ERROR);
        return c->lr;
    }
    FILE *f = fopen(hp, "rb");
    if (!f) {
        ret(c, FS_ERROR_NOT_FOUND);
        return c->lr;
    }
    pthread_mutex_lock(&g_fs_lock);
    uint32_t h = 0;
    for (uint32_t i = 1; i < MAX_FILES; i++)
        if (!g_files[i]) {
            g_files[i] = f;
            h = i;
            break;
        }
    pthread_mutex_unlock(&g_fs_lock);
    if (!h) {
        fclose(f);
        ret(c, (uint32_t)-0x30003); /* FS_ERROR_MAX_FILES */
        return c->lr;
    }
    rl_wiiu_st32(mem, out, h);
    ret(c, 0);
    return c->lr;
}

static FILE *file_of(uint32_t h) { return h && h < MAX_FILES ? g_files[h] : NULL; }

static uint64_t fsa_close_file(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    pthread_mutex_lock(&g_fs_lock);
    FILE *f = file_of(arg(c, 1));
    if (f) {
        fclose(f);
        g_files[arg(c, 1)] = NULL;
    }
    pthread_mutex_unlock(&g_fs_lock);
    ret(c, f ? 0 : FS_ERROR_INVALID_FILEHANDLE);
    return c->lr;
}

/** @brief FSAReadFile(client, buffer, size, count, handle, flags): the number of whole elements read. */
static uint64_t fsa_read_file(rl_ctx *c, uint8_t *mem)
{
    uint32_t buf = arg(c, 1), size = arg(c, 2), count = arg(c, 3);
    pthread_mutex_lock(&g_fs_lock);
    FILE *f = file_of(arg(c, 4));
    size_t n = f && size ? fread(mem + buf, size, count, f) : 0;
    pthread_mutex_unlock(&g_fs_lock);
    ret(c, f ? (uint32_t)n : FS_ERROR_INVALID_FILEHANDLE);
    return c->lr;
}

static uint64_t fsa_set_pos(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    pthread_mutex_lock(&g_fs_lock);
    FILE *f = file_of(arg(c, 1));
    int ok = f && fseek(f, (long)arg(c, 2), SEEK_SET) == 0;
    pthread_mutex_unlock(&g_fs_lock);
    ret(c, ok ? 0 : FS_ERROR_INVALID_FILEHANDLE);
    return c->lr;
}

static uint64_t fsa_stat_file(rl_ctx *c, uint8_t *mem)
{
    pthread_mutex_lock(&g_fs_lock);
    FILE *f = file_of(arg(c, 1));
    struct stat sb;
    int ok = f && fstat(fileno(f), &sb) == 0;
    pthread_mutex_unlock(&g_fs_lock);
    if (ok)
        put_stat(mem, arg(c, 2), &sb);
    ret(c, ok ? 0 : FS_ERROR_INVALID_FILEHANDLE);
    return c->lr;
}

static uint64_t fsa_stat(rl_ctx *c, uint8_t *mem)
{
    char hp[4096];
    struct stat sb;
    if (host_path((const char *)mem + arg(c, 1), hp, sizeof hp) != 0 || stat(hp, &sb) != 0) {
        ret(c, FS_ERROR_NOT_FOUND);
        return c->lr;
    }
    put_stat(mem, arg(c, 2), &sb);
    ret(c, 0);
    return c->lr;
}

/* ---- the table ---- */

static const struct {
    const char *name;
    rl_fn fn;
} g_fns[] = {
    {"ProcUIInit", procui_init_ex},
    {"ProcUIInitEx", procui_init_ex},
    {"ProcUIRegisterCallback", procui_register_callback},
    {"ProcUIProcessMessages", procui_process},
    {"ProcUISubProcessMessages", procui_process},
    {"ProcUIDrawDoneRelease", returns_void},
    {"ProcUIShutdown", returns_void},
    {"ACInitialize", returns_zero},
    {"ACConnectAsync", returns_zero},
    {"ACClose", returns_zero},
    {"ACFinalize", returns_void},
    {"socket_lib_init", returns_zero},
    {"socket_lib_finish", returns_zero},
    {"set_multicast_state", returns_zero},
    {"socket", net_socket},
    {"setsockopt", returns_zero},
    {"send", net_send},
    {"sendto", net_send},
    {"recv", net_recv},
    {"shutdown", returns_zero},
    {"socketclose", returns_zero},
    {"socketlasterr", net_lasterr},
    {"htonl", net_identity},
    {"htons", net_htons},
    {"VPADRead", vpad_read},
    {"VPADSetGyroAngle", returns_void},
    {"FSAOpenFileEx", fsa_open_file},
    {"FSACloseFile", fsa_close_file},
    {"FSAReadFile", fsa_read_file},
    {"FSASetPosFile", fsa_set_pos},
    {"FSAGetStatFile", fsa_stat_file},
    {"FSAGetStat", fsa_stat},
};

rl_fn rl_wiiu_sys_find(const char *name)
{
    for (size_t i = 0; i < sizeof g_fns / sizeof *g_fns; i++)
        if (strcmp(g_fns[i].name, name) == 0)
            return g_fns[i].fn;
    return NULL;
}
