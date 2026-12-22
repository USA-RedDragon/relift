/** @file android_surface.h
 * @brief C ABI for the API 30 subset of the NDK's C++-only surface_control.h.
 */
#ifndef RL_ANDROID_SURFACE_H
#define RL_ANDROID_SURFACE_H
#ifdef __ANDROID__
#include <android/hardware_buffer.h>
#include <android/native_window.h>

typedef struct ASurfaceControl ASurfaceControl;
typedef struct ASurfaceTransaction ASurfaceTransaction;
typedef struct ASurfaceTransactionStats ASurfaceTransactionStats;
enum { ASURFACE_TRANSACTION_VISIBILITY_SHOW = 1, ASURFACE_TRANSACTION_TRANSPARENCY_OPAQUE = 2 };
ASurfaceControl *ASurfaceControl_createFromWindow(ANativeWindow *, const char *);
void ASurfaceControl_release(ASurfaceControl *);
ASurfaceTransaction *ASurfaceTransaction_create(void);
void ASurfaceTransaction_delete(ASurfaceTransaction *);
void ASurfaceTransaction_apply(ASurfaceTransaction *);
void ASurfaceTransaction_setOnComplete(ASurfaceTransaction *, void *, void (*)(void *, ASurfaceTransactionStats *));
void ASurfaceTransaction_reparent(ASurfaceTransaction *, ASurfaceControl *, ASurfaceControl *);
void ASurfaceTransaction_setVisibility(ASurfaceTransaction *, ASurfaceControl *, int8_t);
void ASurfaceTransaction_setBuffer(ASurfaceTransaction *, ASurfaceControl *, AHardwareBuffer *, int);
void ASurfaceTransaction_setBufferTransparency(ASurfaceTransaction *, ASurfaceControl *, int8_t);
void ASurfaceTransaction_setFrameRate(ASurfaceTransaction *, ASurfaceControl *, float, int8_t);
int ASurfaceTransactionStats_getPresentFenceFd(ASurfaceTransactionStats *);
int ASurfaceTransactionStats_getPreviousReleaseFenceFd(ASurfaceTransactionStats *, ASurfaceControl *);
#endif
#endif
