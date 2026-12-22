/** @file Pad.h
 *  @brief The libScePad functions and the controller state relift's PS4 host reads.
 *
 *  Button bits are the public ones listed on psdevwiki.com. The state record is oversized
 *  past its last field so a longer kernel record cannot overrun it.
 */
#ifndef RELIFT_PS4_ORBIS_PAD_H
#define RELIFT_PS4_ORBIS_PAD_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ORBIS_PAD_BUTTON_L3 0x00000002u
#define ORBIS_PAD_BUTTON_R3 0x00000004u
#define ORBIS_PAD_BUTTON_OPTIONS 0x00000008u
#define ORBIS_PAD_BUTTON_UP 0x00000010u
#define ORBIS_PAD_BUTTON_RIGHT 0x00000020u
#define ORBIS_PAD_BUTTON_DOWN 0x00000040u
#define ORBIS_PAD_BUTTON_LEFT 0x00000080u
#define ORBIS_PAD_BUTTON_L2 0x00000100u
#define ORBIS_PAD_BUTTON_R2 0x00000200u
#define ORBIS_PAD_BUTTON_L1 0x00000400u
#define ORBIS_PAD_BUTTON_R1 0x00000800u
#define ORBIS_PAD_BUTTON_TRIANGLE 0x00001000u
#define ORBIS_PAD_BUTTON_CIRCLE 0x00002000u
#define ORBIS_PAD_BUTTON_CROSS 0x00004000u
#define ORBIS_PAD_BUTTON_SQUARE 0x00008000u
#define ORBIS_PAD_BUTTON_TOUCH_PAD 0x00100000u

typedef struct OrbisPadStick {
    uint8_t x;
    uint8_t y;
} OrbisPadStick;

typedef struct OrbisPadAnalogButtons {
    uint8_t l2;
    uint8_t r2;
    uint8_t padding[2];
} OrbisPadAnalogButtons;

typedef struct OrbisPadData {
    uint32_t buttons;
    OrbisPadStick leftStick;
    OrbisPadStick rightStick;
    OrbisPadAnalogButtons analogButtons;
    float orientation[4];
    float acceleration[3];
    float angularVelocity[3];
    uint8_t touchData[24];
    uint8_t connected;
    uint8_t padding0[3];
    uint64_t timestamp;
    uint8_t tail[48];
} OrbisPadData;

_Static_assert(offsetof(OrbisPadData, leftStick) == 0x04, "pad record: left stick");
_Static_assert(offsetof(OrbisPadData, analogButtons) == 0x08, "pad record: triggers");
_Static_assert(offsetof(OrbisPadData, connected) == 0x4c, "pad record: connected flag");
_Static_assert(offsetof(OrbisPadData, timestamp) == 0x50, "pad record: timestamp");
_Static_assert(sizeof(OrbisPadData) >= 0x70, "pad record: size");

int32_t scePadInit(void);
int32_t scePadOpen(int32_t user, int32_t type, int32_t index, const void *param);
int32_t scePadGetHandle(int32_t user, int32_t type, int32_t index);
int32_t scePadClose(int32_t handle);
int32_t scePadReadState(int32_t handle, OrbisPadData *data);

#ifdef __cplusplus
}
#endif

#endif
