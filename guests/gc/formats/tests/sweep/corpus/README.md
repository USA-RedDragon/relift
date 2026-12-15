# GX feedback and rendering probes

Build with devkitPPC and libogc, outside the checkout:

```sh
sweep=$PWD/guests/gc/formats/tests/sweep
out=$HOME/gx-probes
sh "$sweep/corpus/build.sh" "$out/dol"
```

Each `.dol` runs one fixed scene. The only per-program difference is a
selector in initialized data, so the executable sections are identical.
There is one clearing display copy, then sixty copies of the completed
scene, followed by a retrace loop. The programs do not need input or a disc.

* `token` waits for a draw-sync callback and a draw-done callback and
  checks both the token argument and the PE token register (`3141` hex).
* `peek` reads the center color and depth after drawing, pokes both and
  checks the readback. `bbox` checks the inclusive bounds of the blue quad.
* `rtt` copies a four-quadrant image into RGBA8, RGB565 and RGB5A3 textures
  and samples all three after a retrace. `indirect` warps a tiled ramp.
* `zfreeze` draws a farther inset at frozen depth. `ztex` uses the RGB
  bytes of the ramp as Z24, masking only part of the inset. `fog` uses a
  nonconstant range adjustment table. `aa` selects RGB565/Z16 and a
  three-sample pattern for a gradient triangle.
* `nbt3` supplies three indexed normals per vertex and uses emboss texgen.
  `texmtx` selects the translated matrix only on the right-hand quad.
* `dlist` changes the color format inside the list; the subsequent FIFO
  draw relies on that change. `altquad` uses the alternate quad opcode.

The UART prints `GX <name> PASS|FAIL lit=<count>` once, after copy 2.
The three feedback cases check their reported values. The other cases
check that the XFB has lit samples along the center line; this detects
blank output but does **not** establish image correctness. Compare frames
2, 31 and 61 to the software renderer; use the full RGB mean absolute
error, not just the UART result. On the Dolphin SW build tested, color and
depth pokes are no-ops, so `peek` reports the original values twice and
fails even when EFB access is enabled.

## Capture one program

Set `DOLPHIN_USER` to a private user directory configured as described in
`../dolphin-frames.sh`. Set `[Hacks] EFBAccessEnable = True` and
`BBoxEnable = True` in GFX.ini; otherwise reads can return zero or reset
values. Set `[Enhancements] DisableCopyFilter = False` for the hardware
vertical filter. Keep OSREPORT logging enabled to retain the UART result.

```sh
n=token
sh "$sweep/dolphin-frames.sh" "$out/dol/$n.dol" "$out/ref/$n" 10
grep -F 'N[OSREPORT]' "$DOLPHIN_USER/Logs/dolphin.log"
RELIFT_GC_GX_OUT="$out/lift" RELIFT_GC_GX_BUILD_ONLY=1 \
    RELIFT_GC_GX_DOLS="$n=$out/dol/$n.dol" \
    cargo test --release --locked -p relift-gc --test emitted -- gx_dols_from_the_environment --exact
mkdir -p "$out/frames/$n"
RELIFT_VIDEO=headless RELIFT_VK_DEVICE=llvmpipe RELIFT_GC_RTC=1767225600 \
    RELIFT_GC_DUMP="$out/frames/$n:2,31,61" RELIFT_GC_FRAMES=61 \
    timeout 20 "$out/lift/$n/prog" --uart "$out/$n.uart"
python3 -I "$sweep/exampare.py" "$n" "$out/frames/$n" "$out/ref/$n" "$out/compare"
```

Run programs serially. The relift dump counts VI field boundaries, while
Dolphin ImmediateXFB counts display copies; compare the same scene, not a
blank initialization field. Do not stretch the XFB or run a second YUV
conversion. `RELIFT_GC_DUMP_RAW=1` selects pre-conversion EFB display copies
instead, for isolating a copy or scanout difference. For old Dolphin
references captured with its vertical copy filter disabled, use
`RELIFT_GC_DISABLE_COPY_FILTER=1` on relift as well. This folds neighboring
row weights into the center **during the display copy into guest RAM**;
it is not a postprocess or the default. It does not affect texture copies.
