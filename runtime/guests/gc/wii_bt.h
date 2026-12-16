/** @file wii_bt.h
 * @brief Wii USB Bluetooth adapter. All calls on the emulation thread.
 */
#ifndef RL_WII_BT_H
#define RL_WII_BT_H
#include <stddef.h>
#include <stdint.h>

typedef struct rl_wii_bt rl_wii_bt;
rl_wii_bt *rl_wii_bt_create(void);
void rl_wii_bt_destroy(rl_wii_bt *bt);
/** @brief Transfer a USB payload without the setup header. Returns bytes,
 * zero for an outstanding read, or -4 on invalid requests. */
int rl_wii_bt_transfer(rl_wii_bt *bt, uint8_t endpoint, uint8_t *data, size_t size);
void rl_wii_bt_tick(rl_wii_bt *bt, uint64_t milliseconds);
#endif
