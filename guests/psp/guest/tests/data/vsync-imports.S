.set noreorder

#include "pspimport.s"

IMPORT_START "sceDisplay",0x40010000
IMPORT_FUNC "sceDisplay",0x40F1469C,sceDisplayWaitVblankStartMulti
IMPORT_FUNC "sceDisplay",0xA83EF139,sceDisplayAdjustAccumulatedHcount
IMPORT_FUNC "sceDisplay",0x69B53541,sceDisplayGetVblankRest
IMPORT_FUNC "sceDisplay",0x21038913,sceDisplayIsVsync
IMPORT_FUNC "sceDisplay",0x31C4BAA8,sceDisplayGetBrightness
