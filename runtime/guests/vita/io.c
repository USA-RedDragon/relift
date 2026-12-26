/**
 * @file io.c
 * @brief The debug terminal of SceIofilemgr and SceLibKernel, as newlib and
 * applications use it for standard output: sceIoOpen of the device "tty0:",
 * sceIoWrite, sceIoClose, and sceKernelGetStdin, sceKernelGetStdout and
 * sceKernelGetStderr from SceProcessmgr, with the signatures of vita-headers'
 * psp2/io/fcntl.h and psp2/kernel/processmgr.h. A file descriptor is a UID.
 * Text written to the terminal goes to the debug output and the log, as
 * sceClibPrintf's does; reading it returns 0 bytes (no console input).
 *
 * Paths on app0:, ux0:data and savedata0: are files fs.c serves; read,
 * write and close of their descriptors go there too. Any other path stops
 * the program with a report naming the import and the path. Errors are
 * SCE_ERROR_ERRNO_* (vita.h: 0x80010000 plus newlib's errno, as fcntl.h's
 * documented 0x80010018 is EMFILE).
 */
#include "vita.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @brief The terminal handle with uid, or NULL. */
static vita_obj *tty_of(uint32_t uid) { return vita_obj_get(uid, VITA_K_TTY); }

/** @brief A new terminal handle; its UID, or an error. */
static uint32_t tty_new(void)
{
    vita_obj *o = calloc(1, sizeof *o);
    if (!o || vita_obj_add(o, VITA_K_TTY, "tty0:", 0) != 0) {
        free(o);
        return SCE_KERNEL_ERROR_NO_MEMORY;
    }
    return o->uid;
}

/** @brief Handle i of standard input, output and error, made on first use. */
static uint32_t std_handle(unsigned i)
{
    if (!vita_p.std[i] || !tty_of(vita_p.std[i]))
        vita_p.std[i] = tty_new();
    return vita_p.std[i];
}

static int io_open(rl_ctx *c, vita_thread *t)
{
    (void)t;
    char path[256];
    if (!c->r[0] || !vita_read_str(c->r[0], path, sizeof path)) {
        c->r[0] = VITA_EINVAL;
        return RL_OK;
    }
    if (!strcmp(path, "tty0:")) {
        c->r[0] = tty_new();
        return RL_OK;
    }
    if (vita_fs_serves(path)) {
        c->r[0] = vita_fs_open(path, c->r[1], c->r[2]);
        return RL_OK;
    }
    char what[384];
    snprintf(what, sizeof what,
             "import sceIoOpen of SceLibKernel (library NID 0xCAE9ACE6, function NID 0x6C60AC61) opens \"%s\": "
             "devices other than tty0:, app0:, ux0:data and savedata0: are not implemented",
             path);
    return vita_stop(c, what);
}

static int io_write(rl_ctx *c, vita_thread *t)
{
    (void)t;
    uint32_t buf = c->r[1], n = c->r[2], r;
    if (vita_fs_write(c->r[0], buf, n, &r)) {
        c->r[0] = r;
        return RL_OK;
    }
    if (!tty_of(c->r[0])) {
        c->r[0] = VITA_EBADF;
        return RL_OK;
    }
    if ((int32_t)n < 0 || (n && !vita_mem_ok(buf, n, false))) {
        c->r[0] = VITA_EINVAL;
        return RL_OK;
    }
    char chunk[1024];
    for (uint32_t done = 0; done < n;) {
        uint32_t k = n - done < sizeof chunk ? n - done : (uint32_t)sizeof chunk;
        vita_read(buf + done, chunk, k);
        if (vita_p.debug_out)
            vita_p.debug_out(chunk, k);
        rl_log(RL_LOG_DEBUG, "vita", "tty0: %.*s", (int)k, chunk);
        done += k;
    }
    c->r[0] = n;
    return RL_OK;
}

static int io_read(rl_ctx *c, vita_thread *t)
{
    (void)t;
    uint32_t r;
    if (vita_fs_read(c->r[0], c->r[1], c->r[2], &r)) {
        c->r[0] = r;
        return RL_OK;
    }
    c->r[0] = tty_of(c->r[0]) ? 0u : VITA_EBADF;
    return RL_OK;
}

static int io_close(rl_ctx *c, vita_thread *t)
{
    (void)t;
    uint32_t r;
    if (vita_fs_close(c->r[0], &r)) {
        c->r[0] = r;
        return RL_OK;
    }
    vita_obj *o = tty_of(c->r[0]);
    if (!o) {
        c->r[0] = VITA_EBADF;
        return RL_OK;
    }
    vita_obj_remove(o);
    free(o);
    c->r[0] = SCE_OK;
    return RL_OK;
}

static int get_stdin(rl_ctx *c, vita_thread *t)
{
    (void)t;
    c->r[0] = std_handle(0);
    return RL_OK;
}

static int get_stdout(rl_ctx *c, vita_thread *t)
{
    (void)t;
    c->r[0] = std_handle(1);
    return RL_OK;
}

static int get_stderr(rl_ctx *c, vita_thread *t)
{
    (void)t;
    c->r[0] = std_handle(2);
    return RL_OK;
}

/// coverage: vita/imports SceLibKernel:0x6C60AC61 SceIofilemgr:0x34EFD876 SceIofilemgr:0xFDB32293 SceIofilemgr:0xC70B8886 SceProcessmgr:0xC1727F59 SceProcessmgr:0xE5AA625C SceProcessmgr:0xFA5E3ADA
const vita_hle vita_hle_io[] = {
    { VITA_LIB_SCELIBKERNEL, 0x6C60AC61u, "sceIoOpen", io_open },
    { VITA_LIB_SCEIOFILEMGR, 0x34EFD876u, "sceIoWrite", io_write },
    { VITA_LIB_SCEIOFILEMGR, 0xFDB32293u, "sceIoRead", io_read },
    { VITA_LIB_SCEIOFILEMGR, 0xC70B8886u, "sceIoClose", io_close },
    { VITA_LIB_SCEPROCESSMGR, 0xC1727F59u, "sceKernelGetStdin", get_stdin },
    { VITA_LIB_SCEPROCESSMGR, 0xE5AA625Cu, "sceKernelGetStdout", get_stdout },
    { VITA_LIB_SCEPROCESSMGR, 0xFA5E3ADAu, "sceKernelGetStderr", get_stderr },
};
const uint32_t vita_hle_io_count = sizeof vita_hle_io / sizeof vita_hle_io[0];