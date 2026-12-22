#include <stdlib.h>
_Noreturn void tg_fail(const char *, const char *);
_Noreturn void tg64_fail(const char *, const char *);
#define calloc(n, size) NULL
#include "../vk_cb.c"
#undef calloc

int main(int argc, char **argv)
{
    if (argc != 2)
        return 1;
    if (!strcmp(argv[1], "gpu-i386"))
        tg_fail("glReadPixels", "conversion failed");
    if (!strcmp(argv[1], "gpu-lp64"))
        tg64_fail("glReadPixels", "conversion failed");
    vkf_call k = {0};
    cb_new(&k, 1, 0);
    return 1;
}
