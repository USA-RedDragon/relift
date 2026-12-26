/**
 * @file harness.c
 * @brief The end-to-end harness of the Xbox 360 tests: runs the lifted unit on
 * the load image argv[1] names, then reports the dispatch misses and the
 * interpreted instructions (no engine is installed, so none can run) on
 * stderr, and exits with the run's status.
 */
#include "xbox360.h"

#include <stdio.h>
#include <stdlib.h>

extern const rl_unit rl_unit_xbox360;

int main(int argc, char **argv)
{
    if (argc < 2)
        return 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f)
        return 2;
    size_t cap = 1u << 24, len = 0;
    uint8_t *b = malloc(cap);
    if (!b) {
        fclose(f);
        return 2;
    }
    size_t n;
    while ((n = fread(b + len, 1, cap - len, f)) > 0)
        len += n;
    fclose(f);
    int rc = rl_xbox360_run(&rl_unit_xbox360, b, len);
    free(b);
    const rl_ppc_stats *s = rl_ppc_get_stats();
    fprintf(stderr, "xboxbox360: misses %llu interpreted %d traps %llu\n", (unsigned long long)s->misses,
            rl_rtcode_engine() ? -1 : 0, (unsigned long long)s->traps);
    return rc;
}
