#ifndef RELIFT_GENESIS_MD_MAIN_H
#define RELIFT_GENESIS_MD_MAIN_H

#include <relift/m68k/abi.h>

uint64_t md_main_read(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size);
void md_main_write(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size, uint64_t value);

#endif
