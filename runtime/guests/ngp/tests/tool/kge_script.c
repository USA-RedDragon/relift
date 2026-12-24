/**
 * @file kge_script.c
 * @brief Runs a K1GE/K2GE script on the device and prints what it does, for
 * the comparison with ares (check/oracle/ares/kge-compare.py).
 *
 * The script has one event per line: "<clock> w <address> <byte> <priv>",
 * "<clock> r <address>" or "<clock> end" (addresses and bytes in hexadecimal,
 * clocks nondecreasing). Usage: kge_script [--k1] < script. The output has
 * the same lines as ares' kge-step: "r <clock> <address> <byte>",
 * "line <clock> <ti0|int4> <level>", "frame <clock>" with 152 rows of 160
 * three-digit hexadecimal values, and "end <clock>".
 */
#include "kge.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static ngp_kge dev;
static bool prime;

static void on_line(void *user, ngp_kge_line_id line, bool level, uint64_t time)
{
    (void)user;
    if (line == NGP_KGE_FRAME) {
        printf("frame %" PRIu64 "\n", time);
        for (unsigned y = 0; y < NGP_KGE_HEIGHT; y++) {
            for (unsigned x = 0; x < NGP_KGE_WIDTH; x++)
                printf("%03x", dev.fb[y * NGP_KGE_WIDTH + x]);
            printf("\n");
        }
        return;
    }
    printf("line %" PRIu64 " %s %u\n", time, line == NGP_KGE_TI0 ? "ti0" : "int4", level ? 1u : 0u);
}

int main(int argc, char **argv)
{
    (void)prime;
    ngp_kge_reset(&dev, argc > 1 && strcmp(argv[1], "--k1") == 0 ? NGP_KGE_K1 : NGP_KGE_K2, on_line, NULL);
    char text[160];
    while (fgets(text, sizeof text, stdin)) {
        uint64_t t;
        char kind[8];
        unsigned a = 0;
        unsigned d = 0;
        unsigned p = 1;
        if (sscanf(text, "%" SCNu64 " %7s %x %x %u", &t, kind, &a, &d, &p) < 2)
            continue;
        if (kind[0] == 'w') {
            ngp_kge_write(&dev, t, a, (uint8_t)d, p != 0);
        } else if (kind[0] == 'r') {
            unsigned v = ngp_kge_read(&dev, t, a);
            printf("r %" PRIu64 " %04x %02x\n", t, a, v);
        } else {
            ngp_kge_catch_up(&dev, t);
            printf("end %" PRIu64 "\n", t);
        }
    }
    return 0;
}
