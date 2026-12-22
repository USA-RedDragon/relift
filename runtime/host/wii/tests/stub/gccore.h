#ifndef TEST_GCCORE_H
#define TEST_GCCORE_H
#include <stddef.h>
#include <stdint.h>
#define TRUE 1
#define FALSE 0
#define COLOR_BLACK 0u
#define AI_SAMPLERATE_48KHZ 0u
#define PAD_BUTTON_UP (1u << 0)
#define PAD_BUTTON_DOWN (1u << 1)
#define PAD_BUTTON_LEFT (1u << 2)
#define PAD_BUTTON_RIGHT (1u << 3)
#define PAD_BUTTON_A (1u << 4)
#define PAD_BUTTON_B (1u << 5)
#define PAD_BUTTON_START (1u << 6)
#define PAD_BUTTON_X (1u << 7)
#define PAD_TRIGGER_L (1u << 8)
#define PAD_TRIGGER_R (1u << 9)
#define PAD_TRIGGER_Z (1u << 10)
typedef struct { unsigned fbWidth, xfbHeight; } GXRModeObj;
void VIDEO_Init(void);
GXRModeObj *VIDEO_GetPreferredMode(void *unused);
void VIDEO_Configure(GXRModeObj *mode);
void *SYS_AllocateFramebuffer(GXRModeObj *mode);
void VIDEO_ClearFrameBuffer(GXRModeObj *mode, void *pixels, uint32_t color);
size_t VIDEO_GetFrameBufferSize(GXRModeObj *mode);
unsigned VIDEO_PadFramebufferWidth(unsigned width);
void DCFlushRange(void *p, size_t size);
void VIDEO_SetNextFramebuffer(void *p);
void VIDEO_SetBlack(int black);
void VIDEO_Flush(void);
void VIDEO_WaitVSync(void);
void *VIDEO_GetCurrentFramebuffer(void);
void AUDIO_Init(void *unused);
void AUDIO_SetDSPSampleRate(unsigned rate);
void AUDIO_RegisterDMACallback(void (*callback)(void));
void AUDIO_StartDMA(void);
void AUDIO_StopDMA(void);
void AUDIO_InitDMA(uintptr_t addr, size_t size);
void PAD_ScanPads(void);
unsigned PAD_ButtonsHeld(unsigned i);
#endif
