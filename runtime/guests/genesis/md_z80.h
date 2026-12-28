#ifndef RELIFT_GENESIS_MD_Z80_H
#define RELIFT_GENESIS_MD_Z80_H

#include <relift/z80/abi.h>

void md_z80_check(rl_ctx *c, uint16_t pc, uint32_t mask, uint32_t expected);
uint32_t md_z80_opcode_word(rl_ctx *c, uint16_t pc);
_Noreturn void md_z80_opcode_miss(uint16_t pc);
uint64_t md_z80_read(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size);
void md_z80_write(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size, uint64_t value);

#endif
