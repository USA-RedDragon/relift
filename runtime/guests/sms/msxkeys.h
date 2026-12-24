/**
 * @file msxkeys.h
 * @brief The MSX keyboard matrix as the window and the input scripts name it: 88 keys, key i at row i / 8 and
 * column i % 8 of the international layout (MSX Technical Handbook, keyboard matrix; MSX.org wiki "Keyboard
 * matrix"), rows 0 to 10. A key has the control id of the `msx1` port set's keyboard port and the name the ares
 * oracle's input scripts give it (`k:NAME`, the Japanese layout's names for the same positions).
 */
#ifndef RELIFT_SMS_MSXKEYS_H
#define RELIFT_SMS_MSXKEYS_H

#include <stdint.h>

#include "ppi8255.h"

/** @brief The number of keys of the matrix. */
#define SMS_MSX_KEY_COUNT 88u

/** @brief The control id of key index, or NULL past the last key. */
const char *sms_msx_key_id(unsigned index);
/** @brief The key's name in an oracle script (without `k:`), or NULL past the last key. */
const char *sms_msx_key_oracle(unsigned index);
/** @brief The index of the key an oracle script names (compared without case), or -1. */
int sms_msx_key_find(const char *oracle);
/** @brief Sets the key's bit in a matrix of SMS_PPI_ROWS row bytes. */
void sms_msx_key_press(uint8_t rows[SMS_PPI_ROWS], unsigned index);

#endif
