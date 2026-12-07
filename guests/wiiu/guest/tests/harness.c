/**
 * @file harness.c
 * @brief The end-to-end harness of the Wii U tests: runs the lifted unit on
 * the load image argv[1] names and exits with the program's status.
 */
#include "wiiu.h"

#include <stdio.h>
#include <stdlib.h>

extern const rl_unit rl_unit_wiiu;

int main(int argc, char **argv)
{
    if (argc < 2)
        return 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f)
        return 2;
    size_t cap = 1u << 24, len = 0;
    uint8_t *b = malloc(cap);
    if (!b)
        return 2;
    size_t n;
    while ((n = fread(b + len, 1, cap - len, f)) > 0)
        len += n;
    fclose(f);
    return rl_wiiu_main(&rl_unit_wiiu, b, len);
}
