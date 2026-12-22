/** @file nds_slot1.h
 * @brief Include before the synthetic DS fixture's generated program.c only.
 * Run the resulting JSPI module with nds_slot1.mjs.
 */
#include "ndsmain.h"
#include "slot1.h"
#include <stdio.h>
#include <string.h>

static void edge(void *user, bool asserted, uint64_t tick) {}
static uint8_t transfer(void *user, uint8_t tx, uint64_t tick) { return (uint8_t)~tx; }
static void reset(void *user, uint64_t tick) { fputs("slot reset\n", stderr); }
static uint8_t image[] = {0x12, 0x34};
static void destroy(void *user)
{
    fprintf(stderr, "slot destroy %02x%02x\n", image[0], image[1]);
    memset(image, 0, sizeof image);
}
static bool reject;

static int install(rl_nds *m)
{
    const rl_nds_slot1_device device = {
        .select = edge, .transfer = transfer, .reset = reset, .destroy = destroy, .save_data = image, .save_size = sizeof image};
    if (rl_nds_slot1_install(m, &device) != 0)
        return -1;
    rl_nds_slot1_dirty(m, 0);
    return reject ? -1 : 0;
}

static int slot_main(const rl_nds_program *p, int argc, char **argv)
{
    reject = argc > 1 && !strcmp(argv[1], "reject");
    rl_nds_program program = *p;
    program.title = argc > 1 ? argv[1] : "original";
    return rl_nds_main_with_slot1(&program, argc, argv, install);
}
#define rl_nds_main slot_main
