# Bundled screen shaders

The `.slangp` wrappers, `copy.slang` (the identity pass), and Scanlines are relift code, MIT.
The other `.slang` files come from [libretro/slang-shaders at 3f4b8a3570d77de3f954effe053f62e855350885](https://github.com/libretro/slang-shaders/tree/3f4b8a3570d77de3f954effe053f62e855350885), with trailing whitespace removed. The notices travel with the source in the binary and in the extracted cache files.

| Menu label | Upstream path | License |
| --- | --- | --- |
| xBR Level 2 | `edge-smoothing/xbr/shaders/xbr-lv2-standalone.slang` | MIT, Hyllian (2011–2022) |
| HQ2x (Halphon) | `edge-smoothing/hqx/shaders/hq2x-halphon.slang` | MIT, Lior Halphon (2015–2016), slang port by hunterk |
| ScaleFX | `edge-smoothing/scalefx/shaders/scalefx-pass0.slang` through `scalefx-pass4.slang` | MIT, Sp00kyFox (2016) |
| CRT (Lottes) | `crt/shaders/crt-lottes.slang` | Public domain, Timothy Lottes |
| LCD grid (LCD3x) | `handheld/shaders/lcd3x.slang` | Public domain, Gigaherz |

The built-in LCD3x limits the grid to one cell per three display pixels so 1:1 output does not tint white. The built-in CRT-Lottes normalizes the scanline weights at 1–2x, fading back to the upstream intensities at 3x to avoid moiré. These changes do not affect user files.

The HQ2x and ScaleFX wrappers use relift's identity pass for input aliases and resizing the reconstructed frame to the viewport. This keeps ScaleFX's 3x reconstruction independent of window size. No libretro stock shader, LUT or other supporting asset is required.
