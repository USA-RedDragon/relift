/** @file pokeminimain.h @brief Native entry point and generated program data
 * for Pokémon Mini. */
#ifndef RELIFT_POKEMINIMAIN_H
#define RELIFT_POKEMINIMAIN_H

#include <relift/abi_core.h>

/** @brief One discovered RAM instruction and the bytes it was lifted from. */
typedef struct rl_pokemini_ram_insn {
    uint32_t addr;
    uint8_t size;
    uint8_t bytes[4];
} rl_pokemini_ram_insn;

/** @brief A lifted unit and its expected RAM contents. */
typedef struct rl_pokemini_ram_group {
    const rl_pokemini_ram_insn *insns;
    uint32_t count;
    const rl_unit *unit;
} rl_pokemini_ram_group;

/** @brief Compiled cartridge and its dispatch tables. */
typedef struct rl_pokemini_program {
    const char *title;
    const uint8_t *rom;
    size_t rom_len;
    const rl_unit *const *units;
    uint32_t unit_count;
    const rl_pokemini_ram_group *rams;
    uint32_t ram_count;
} rl_pokemini_program;

/** @brief Starts at the cartridge's reset slot without executing a BIOS. */
int rl_pokemini_main(const rl_pokemini_program *p, int argc, char **argv);

#endif
