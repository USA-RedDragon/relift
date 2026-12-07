#!/bin/sh
# dolphin-frames.sh DOL OUTDIR SECONDS: Dolphin software renderer, frame dumps (640x528) into OUTDIR.
lane=$(cd "$(dirname "$0")/.." && pwd)
rm -f "$lane/dolphin-sw/Logs/dolphin.log"; rm -rf "$lane/dolphin-sw/Dump/Frames"; mkdir -p "$lane/dolphin-sw/Dump/Frames" "$2"
QT_QPA_PLATFORM=xcb xvfb-run -a timeout -s KILL "$3" dolphin-emu -u "$lane/dolphin-sw" -b -v Software -e "$1" > /dev/null 2>&1
mv "$lane/dolphin-sw/Dump/Frames/"framedump_*.png "$2"/ 2>/dev/null
ls "$2" | wc -l
