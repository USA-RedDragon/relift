/** @file agc_shader_layout.h
 * @brief AGC v24 header and nested user table shared with the relocation witness. */
#ifndef RL_ORBIS_AGC_SHADER_LAYOUT_H
#define RL_ORBIS_AGC_SHADER_LAYOUT_H

#include <stdint.h>

typedef struct agc_shader_header {
    uint32_t magic, version;
    uint64_t user, code, cx, sh, specials, inputs, outputs;
    uint32_t size, length, constants, target, input_count;
    uint16_t scratch, output_count, special_size;
    uint8_t stage, cx_count, sh_count, padding[3];
} agc_shader_header;

typedef struct agc_shader_user {
    uint64_t tables[5];
    uint16_t eud, srt, counts[5], padding;
} agc_shader_user;

_Static_assert(sizeof(agc_shader_header) == 96 && sizeof(agc_shader_user) == 56, "AGC header layout");

#endif
