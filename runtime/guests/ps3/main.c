/**
 * @file main.c
 * @brief The start of a program `relift build` made: reads the folder options and runs the embedded ELF over its
 * lifted units under rl_window_main, so the RSX's flips reach a window when a window backend is up (rsx.h) and the run
 * stays headless otherwise.
 */
#include "ps3.h"
#include "rsx.h"

#include <relift/window.h>

#include <stdio.h>
#include <string.h>

typedef struct launch {
    const rl_ps3_program *p;
    const char *root;
} launch;

static int body(void *arg)
{
    const launch *l = arg;
    const rl_window_backend *b = rl_window_backend_current();
    rl_window *w = b && b->present_rgb ? b->open("relift PS3", 1280, 720) : NULL;
    rl_ps3_rsx_set_window(w);
    int r = rl_ps3_run(l->p->ppu, l->p->spu, l->p->elf, l->p->elf_len, l->root);
    rl_ps3_rsx_set_window(NULL);
    if (w)
        b->close(w);
    return r;
}

int rl_ps3_main(const rl_ps3_program *p, int argc, char **argv)
{
    const char *root = p->root, *bdvd = p->bdvd;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--root") && i + 1 < argc)
            root = argv[++i];
        else if (!strcmp(argv[i], "--dev-bdvd") && i + 1 < argc)
            bdvd = argv[++i];
        else {
            fprintf(stderr, "ps3: unknown option %s (options: --root DIR, --dev-bdvd DIR)\n", argv[i]);
            return 2;
        }
    }
    if (!rl_ps3_fs_mount_bdvd(bdvd && *bdvd ? bdvd : NULL))
        return 64;
    launch l = {.p = p, .root = root};
    return rl_window_main(body, &l);
}
