/**
 * @file sysfont.h
 * @brief relift's own system font (sysfont.c, generated from
 * guests/3ds/formats/sysfont/glyphs.txt): a BCFNT whose pointers are file
 * offsets, and the offsets of those pointer words.
 */
#pragma once

#include <stdint.h>

extern const uint32_t ctr_sysfont_size;
extern const uint8_t ctr_sysfont[];
extern const uint32_t ctr_sysfont_pointer_count;
extern const uint32_t ctr_sysfont_pointers[];
