#!/bin/sh
# dolphin-frames.sh DOL OUTDIR SECONDS: Dolphin software renderer, frame dumps into OUTDIR.
# The user folder's Config/GFX.ini needs [Settings] AspectRatio = 6 ("Raw Internal Resolution") beside
# DumpFramesAsImages and InternalResolutionFrameDumps: then the dump is the XFB itself, 640x480. With the default
# (Auto) Dolphin scales the dump to the VI's analog aspect, 640x528 on NTSC (700x576 on PAL), blending rows.
# GFX.ini also needs [Hacks] ImmediateXFBEnable = True (checked; the run is refused without it): Dolphin then presents
# and dumps each copy to the XFB as it is made (BPStructs.cpp:378-381), so dump N is copy N. Without it Dolphin
# presents once per VI field and the dump keeps one pending readback (FrameDumper.cpp DumpCurrentFrame), written only at
# the next copy (after_frame_event, BPStructs.cpp:370): a field presented before that copy replaces the pending frame,
# so some copies are never dumped (lesson19 at one copy per field: 10, 20, 31, 42, ... missing) and the numbers drift.
# Config/Dolphin.ini: [Core] EnableCustomRTC = True, CustomRTCValue = RELIFT_GC_RTC (1767225600).
# The backend's config name is "Software Renderer" (VideoBackends/Software/VideoBackend.h); Dolphin keeps its
# default (hardware) backend for a name it does not know, silently, so the log is checked after the run: a
# hardware backend logs its driver (OGLConfig, Vulkan) and its shader cache, which the software renderer never does.
# Dolphin runs with core dumps off (ulimit -c 0, for Dolphin only): a crash otherwise has systemd-coredump write its
# whole address space, fastmem reservation included, to / before compressing it (it filled / on 2026-12-07). At the
# time limit it gets SIGTERM, its own clean shutdown; SIGKILL follows only if it still runs 30 s later.
# DOLPHIN_USER: the Dolphin user folder (default: dolphin-sw beside the folder holding this script, as in a lane).
if [ -n "${TMPDIR:-}" ] && [ -z "${RELIFT_TEST_TMP_MOUNT:-}" ]; then
    root=$(cd "$(dirname "$0")/../../../../.." && pwd)
    exec sh "$root/runtime/tools/test-tmp-mount.sh" rw sh "$0" "$@"
fi
u=${DOLPHIN_USER:-$(cd "$(dirname "$0")/.." && pwd)/dolphin-sw}
log="$u/Logs/dolphin.log"
if ! grep -qx 'ImmediateXFBEnable = True' "$u/Config/GFX.ini" 2>/dev/null; then
    echo "dolphin-frames: $u/Config/GFX.ini lacks [Hacks] ImmediateXFBEnable = True (dump N would not be copy N)" >&2
    exit 1
fi
rm -f "$log"; rm -rf "$u/Dump/Frames"; mkdir -p "$u/Dump/Frames" "$2"
(ulimit -c 0; QT_QPA_PLATFORM=xcb exec xvfb-run -a timeout -k 30 "$3" dolphin-emu -u "$u" -b -v "Software Renderer" -e "$1") \
    > /dev/null 2>&1
if [ ! -s "$log" ] || grep -q 'VideoBackends/OGL/\|VideoBackends/Vulkan/\|VideoCommon/ShaderCache\|VideoCommon/PixelShaderGen' "$log"; then
    echo "dolphin-frames: not the software renderer (or no log at $log); frames discarded" >&2
    rm -rf "$u/Dump/Frames"
    exit 1
fi
mv "$u/Dump/Frames/"framedump_*.png "$2"/ 2>/dev/null
ls "$2" | wc -l
