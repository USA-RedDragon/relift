#!/usr/bin/env bash
# Private, muted Dolphin configuration. A fresh directory prevents stale captures.
set -euo pipefail
ulimit -c 0
u=$(realpath -m "$2")
mkdir "$u"
mkdir "$u/Config"
printf '%s\n' '[Core]' 'SkipIPL = True' 'FallbackRegion = NTSC-U' \
    '[Interface]' 'ConfirmStop = False' '[Analytics]' 'PermissionAsked = True' 'Enabled = False' \
    '[AutoUpdate]' 'UpdateTrack = ' '[Movie]' 'DumpFrames = True' '[DSP]' 'DumpAudio = True' \
    'Backend = No Audio Output' 'Volume = 0' >"$u/Config/Dolphin.ini"
printf '%s\n' '[Settings]' 'AspectRatio = 6' 'DumpFramesAsImages = True' 'InternalResolutionFrameDumps = True' \
    '[Hacks]' 'ImmediateXFBEnable = False' >"$u/Config/GFX.ini"
printf '%s\n' '[Options]' 'Verbosity = 4' 'WriteToFile = True' '[Logs]' 'OSREPORT = True' \
    'OSREPORT_HLE = True' 'BOOT = True' 'CORE = True' >"$u/Config/Logger.ini"
export QT_QPA_PLATFORM=xcb LIBGL_ALWAYS_SOFTWARE=1 SDL_AUDIODRIVER=dummy
xvfb-run -a timeout -k 30 12 dolphin-emu -u "$u" -b -v 'Software Renderer' -e "$(realpath "$1")" \
    >"$u/console.log" 2>&1 || test $? = 124
grep -E 'Wii mode|frames [0-9]+ crc|audio frames|DMA queued|DONE rc' "$u/Logs/dolphin.log"
grep -q 'DONE rc=0' "$u/Logs/dolphin.log"
