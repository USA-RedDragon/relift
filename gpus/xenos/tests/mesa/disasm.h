#ifndef RELIFT_DISASM_H
#define RELIFT_DISASM_H

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

typedef enum {
   MESA_SHADER_VERTEX = 0,
   MESA_SHADER_FRAGMENT = 4,
} mesa_shader_stage;

enum debug_t {
   PRINT_RAW = 0x1,
   PRINT_VERBOSE = 0x2,
   PRINT_STATS = 0x4,
   EXPAND_REPEAT = 0x8,
};

int disasm_a2xx(const uint32_t *dwords, int sizedwords, int level,
                mesa_shader_stage type);
void disasm_a2xx_set_debug(enum debug_t debug);

#endif
