/**
 * @file hle.c
 * @brief The firmware functions a module imports, served high-level by the
 * stable identifiers of relift/psp/hle.h: the program's exit, its writes to
 * stdout and stderr, and the callback setup a homebrew program does first.
 * Error codes are the firmware's (pspsdk's pspkerror.h).
 */
#include "psp_int.h"

#include <stdio.h>

enum {
    SCE_KERNEL_ERROR_BADF = 0x80010009u,
};

static uint32_t arg(const rl_ctx *c, unsigned i) { return c->r[4 + i]; }

static void ret(rl_ctx *c, uint32_t v) { c->r[2] = v; }

static int io_write(rl_psp *m, rl_ctx *c)
{
    uint32_t fd = arg(c, 0), buf = arg(c, 1), size = arg(c, 2);
    if (fd != 1 && fd != 2) {
        ret(c, SCE_KERNEL_ERROR_BADF);
        return 0;
    }
    if (size != 0 && !rl_psp_plain(buf, size))
        return rl_guest_fatal(c, "psp", "sceIoWrite of %u bytes from 0x%08x: not in memory", size, buf);
    if (size != 0)
        m->sink(m->sink_user, (int)fd, m->mem + (buf & RL_PSP_PHYS_MASK), size);
    ret(c, size);
    return 0;
}

int rl_psp_hle(rl_ctx *c, uint8_t *mem, uint32_t id, uint32_t nid, const char *library)
{
    (void)mem;
    rl_psp *m = c->machine;
    switch (id) {
    case RL_PSP_HLE_EXIT_GAME:
        fflush(stdout);
        rl_process_exit(0);
        return RL_PENDING;
    case RL_PSP_HLE_EXIT_GAME_WITH_STATUS:
        fflush(stdout);
        rl_process_exit(arg(c, 0));
        return RL_PENDING;
    case RL_PSP_HLE_REGISTER_EXIT_CALLBACK:
        m->exit_callback = arg(c, 0);
        ret(c, 0);
        return 0;
    case RL_PSP_HLE_CREATE_CALLBACK:
        ret(c, m->next_uid++);
        return 0;
    case RL_PSP_HLE_SLEEP_THREAD_CB:
    case RL_PSP_HLE_SLEEP_THREAD:
        return rl_guest_fatal(c, "psp", "%s.%08X: the only thread sleeps and nothing can wake it", library, nid);
    case RL_PSP_HLE_IO_WRITE:
        return io_write(m, c);
    case RL_PSP_HLE_STDOUT:
        ret(c, 1);
        return 0;
    case RL_PSP_HLE_STDERR:
        ret(c, 2);
        return 0;
    default:
        return rl_guest_fatal(c, "psp", "import %s NID 0x%08X is not served (no HLE function)", library, nid);
    }
}
