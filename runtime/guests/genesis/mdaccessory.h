#ifndef RELIFT_GENESIS_MDACCESSORY_H
#define RELIFT_GENESIS_MDACCESSORY_H

#include "mdio.h"
#include "mdprinter.h"
#include <relift/input.h>

typedef struct md_accessories {
    uint64_t keys[3][4];
    rl_mdprinter printer;
} md_accessories;

/** @brief Hidden startup options; call before applying settings files and arguments. */
bool md_accessories_declare(void);
/** @brief Populate the physical ports of an already reset chip. */
void md_accessories_attach(md_accessories *a, md_io *io);
/** @brief Sample MODE once at power-on for six-button pads directly attached to the console. */
void md_accessories_power_on_pads(md_io *io, const uint16_t player_buttons[RL_INPUT_PADS]);
/** @brief Sample once per guest frame. Player buttons are already resolved from the runner's bindings. */
void md_accessories_sample(md_accessories *a, md_io *io, const rl_input_snapshot *s,
                           const uint16_t player_buttons[RL_INPUT_PADS]);
/** @brief Publish the pending print before shutdown; the caller provides its per-game writable directory. */
bool md_accessories_flush(md_accessories *a, const char *save_dir);
/** @brief Discard unflushed output and disconnect the printer sink before releasing its storage. */
void md_accessories_free(md_accessories *a, md_io *io);

#endif
