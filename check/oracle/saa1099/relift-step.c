/**
 * @file relift-step.c
 * @brief Runs relift's SAA1099 (runtime/chips/saa1099) from a script in the
 * format of saasound-step.cpp and prints one line per sample: the left and
 * right values rl_saa1099_generate makes.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "saa1099.h"

typedef struct {
    char kind;
    long at;
    unsigned v;
} op;

int main(void)
{
    static op ops[1u << 20];
    size_t n = 0;
    long end = 0;
    char ln[256];
    while (fgets(ln, sizeof ln, stdin)) {
        char *h = strchr(ln, '#');
        if (h)
            *h = 0;
        char k;
        long at;
        unsigned v = 0;
        int got = sscanf(ln, " %c %ld %x", &k, &at, &v);
        if (got < 2)
            continue;
        if (k == 'e') {
            end = at;
            continue;
        }
        if (n < sizeof ops / sizeof ops[0])
            ops[n++] = (op){k, at, v};
    }
    rl_saa1099 s;
    rl_saa1099_reset(&s);
    size_t i = 0;
    for (long t = 0; t < end; t++) {
        for (; i < n && ops[i].at <= t; i++) {
            if (ops[i].kind == 'a')
                rl_saa1099_control_w(&s, (uint8_t)ops[i].v);
            else
                rl_saa1099_data_w(&s, (uint8_t)ops[i].v);
        }
        int16_t lr[2];
        rl_saa1099_generate(&s, lr, 1);
        printf("%d %d\n", lr[0], lr[1]);
    }
    return 0;
}
