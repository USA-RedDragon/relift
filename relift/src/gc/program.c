#include <relift/finish.h>
#include "gcmain.h"
#include "dol/rels.h"
#include "rlfl.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const rl_unit rl_gc_unit, rl_gc_app_unit;
extern const rl_gc_code_region rl_gc_traced[], rl_gc_app_traced[];
extern const uint32_t rl_gc_traced_count, rl_gc_app_traced_count;

int main(int argc, char **argv)
{
    if (rlfl_abi() != RLFL_ABI) {
        fprintf(stderr, "relift-gc: incompatible Flipper library\n");
        return rl_finish_main(1);
    }
    const rl_unit *units[] = {&rl_gc_unit, &rl_gc_app_unit};
    /* The loader, like the exception vectors, isn't in the DOL. Validate
     * dispatch against its lifted bytes once BS2 has read it into MEM1. */
    /* The code the apploader's entry copies (a Wii apploader's stub at 0x8132FF80) runs at its destination. */
    uint32_t count = rl_gc_traced_count + rl_gc_app_traced_count + 1;
    rl_gc_code_region *regions = calloc(count, sizeof *regions);
    char **args = calloc((size_t)argc + 3, sizeof *args);
    if (!regions || !args)
        return rl_finish_main(1);
    memcpy(regions, rl_gc_traced, rl_gc_traced_count * sizeof *regions);
    memcpy(regions + rl_gc_traced_count, rl_gc_app_traced, rl_gc_app_traced_count * sizeof *regions);
    regions[count - 1] = (rl_gc_code_region){0x81200000, APP_LEN, loader};
    rl_gc_program p = {units, 2, dol, DOL_LEN, regions, count, MODEL};
    rl_gc_register_rels();
    args[0] = argv[0];
    args[1] = "--disc";
    args[2] = DISC;
    memcpy(args + 3, argv + 1, (size_t)(argc - 1) * sizeof *args);
    int status = rl_gc_main(&p, argc + 2, args);
    free(args);
    free(regions);
    return rl_finish_main(status);
}
