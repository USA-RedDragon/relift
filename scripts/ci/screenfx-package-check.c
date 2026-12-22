#include "rlsfx.h"
#include <stdio.h>
#include <string.h>

int main(void)
{
    if (rlsfx_abi() != RLSFX_ABI || rlsfx_look_count() == 0)
        return 1;
    for (uint32_t i = 0; i < rlsfx_look_count(); ++i) {
        const char *name = rlsfx_look_name(i);
        const char *label = rlsfx_look_label(i);
        if (!name || !*name || !label || !*label)
            return 2;
        printf("%s: %s\n", name, label);
        for (uint32_t j = 0; j < i; ++j)
            if (strcmp(name, rlsfx_look_name(j)) == 0)
                return 3;
    }
    char why[256];
    if (rlsfx_look_write(NULL, NULL, why, sizeof why) || rlsfx_new(NULL, NULL, why, sizeof why) ||
        rlsfx_passes(NULL) || rlsfx_frame(NULL, 0, NULL, NULL, 0, why, sizeof why))
        return 4;
    rlsfx_free(NULL);
    return rlsfx_look_name(rlsfx_look_count()) != NULL;
}
