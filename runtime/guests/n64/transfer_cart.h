#ifndef RELIFT_N64_TRANSFER_CART_H
#define RELIFT_N64_TRANSFER_CART_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief A cartridge owned by the shared Game Boy device library. */
typedef struct rlgbcart rlgbcart;

rlgbcart *rlgbcart_open(const uint8_t *rom, size_t len);
void rlgbcart_close(rlgbcart *cart);
int32_t rlgbcart_reset(rlgbcart *cart);
uint8_t rlgbcart_read(const rlgbcart *cart, uint16_t address);
bool rlgbcart_write(rlgbcart *cart, uint16_t address, uint8_t value);
uint8_t *rlgbcart_sram(rlgbcart *cart, size_t *len);
bool rlgbcart_flash_import(void *cart, const uint8_t *bytes, size_t len);
bool rlgbcart_flash_export(void *cart, uint8_t *bytes, size_t len);
bool rlgbcart_flash_take_dirty(rlgbcart *cart);

#endif
