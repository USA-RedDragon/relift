#!/bin/sh
# dolphin-frames.sh DOL OUTDIR SECONDS: Dolphin software renderer, frame dumps into OUTDIR.
# The user folder's Config/GFX.ini needs [Settings] AspectRatio = 6 ("Raw Internal Resolution") beside
# DumpFramesAsImages and InternalResolutionFrameDumps: then the dump is the XFB itself, 640x480. With the default
# (Auto) Dolphin scales the dump to the VI's analog aspect, 640x528 on NTSC (700x576 on PAL), blending rows.
# Config/Dolphin.ini: [Core] EnableCustomRTC = True, CustomRTCValue = RELIFT_GC_RTC (1767225600).
lane=$(cd "$(dirname "$0")/.." && pwd)
rm -f "$lane/dolphin-sw/Logs/dolphin.log"; rm -rf "$lane/dolphin-sw/Dump/Frames"; mkdir -p "$lane/dolphin-sw/Dump/Frames" "$2"
QT_QPA_PLATFORM=xcb xvfb-run -a timeout -s KILL "$3" dolphin-emu -u "$lane/dolphin-sw" -b -v Software -e "$1" > /dev/null 2>&1
mv "$lane/dolphin-sw/Dump/Frames/"framedump_*.png "$2"/ 2>/dev/null
ls "$2" | wc -l
