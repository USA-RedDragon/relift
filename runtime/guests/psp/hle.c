/**
 * @file hle.c
 * @brief The firmware functions a module imports, served high-level by the
 * stable identifiers of relift/psp/hle.h: the program's exit and the
 * standard descriptors here, the thread manager, sysmem and clock in
 * kernel.c, the files in io.c. Error codes are the firmware's (pspsdk's
 * pspkerror.h).
 */
#include "display.h"

#include <stdio.h>

int rl_psp_hle(rl_ctx *c, uint8_t *mem, uint32_t id, uint32_t nid, const char *library)
{
    (void)mem;
    rl_psp *m = c->machine;
    int rc = 0;
    rl_psp_enter(m);
    switch (id) {
    case RL_PSP_HLE_EXIT_GAME:
    case RL_PSP_HLE_SELF_STOP_UNLOAD_MODULE:
    case RL_PSP_HLE_STOP_UNLOAD_SELF_MODULE:
        fflush(stdout);
        rl_process_exit(0);
        return RL_PENDING;
    case RL_PSP_HLE_EXIT_GAME_WITH_STATUS:
        fflush(stdout);
        rl_process_exit(rl_psp_arg(c, 0));
        return RL_PENDING;
    case RL_PSP_HLE_REGISTER_EXIT_CALLBACK:
        m->exit_callback = rl_psp_arg(c, 0);
        rl_psp_ret(c, 0);
        rl_psp_arm(m);
        return 0;
    case RL_PSP_HLE_STDIN:
        rl_psp_ret(c, 0);
        rl_psp_arm(m);
        return 0;
    case RL_PSP_HLE_STDOUT:
        rl_psp_ret(c, 1);
        rl_psp_arm(m);
        return 0;
    case RL_PSP_HLE_STDERR:
        rl_psp_ret(c, 2);
        rl_psp_arm(m);
        return 0;
    default:
        if (id != RL_PSP_HLE_UNKNOWN && (rl_psp_display_hle(m, c, id, &rc) || rl_psp_ctrl_hle(m, c, id, &rc) ||
                                         rl_psp_kernel_hle(m, c, id, &rc) || rl_psp_io_hle(m, c, id, &rc))) {
            rl_psp_arm(m);
            return rc;
        }
        return rl_guest_fatal(c, "psp", "import %s NID 0x%08X is not served (no HLE function)", library, nid);
    }
}