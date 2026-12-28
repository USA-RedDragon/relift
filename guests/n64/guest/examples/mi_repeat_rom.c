#include "n64main.h"

const rl_rsp_image *const rl_n64_rsp_images[] = {NULL};
const uint32_t rl_n64_rsp_count = 0;

static void *headless_renderer(rl_n64 *m, void *gipa, char *why, size_t cap)
{
    (void)m;
    (void)gipa;
    if (cap)
        why[0] = 0;
    return NULL;
}

const rl_n64_renderer rl_n64_prdp = {.create = headless_renderer};
int relift_info_main(void) { return 0; }
