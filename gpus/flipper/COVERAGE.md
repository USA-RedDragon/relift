# gpus/flipper: the GX register set and what is drawn

Sources, facts only: YAGCD chapter 5 (the BP, CP and XF registers), libogc's
`gx.h` and `gx_struct.h` (the field values), Dolphin's software renderer as
the behavioural oracle (never its code). Every mode below has a cell in the
conformance sweep (`gx/sweep` in the lane folder, `guests/gc/guest/tests/sweep`
once landed): a homebrew that draws one 32x32 cell per mode over fixed inputs,
run by relift and by Dolphin's software renderer, compared cell by cell
(`compare.py`). A mode counts as covered when its cells match.

Status: `ok` = drawn and its sweep cells match Dolphin; `part` = drawn for
some values; `no` = not drawn (the draw is skipped and named, or the field is
ignored); `n/a` = nothing to draw (timing, interrupts, FIFO plumbing).

## BP (command 0x61, 24-bit registers)

| BP | Register | Fields | Status | Sweep category |
|---|---|---|---|---|
| 0x00 | GEN_MODE | texgens, colour channels, TEV stages, cull mode | ok | cull, tev-chain |
| 0x00 | GEN_MODE | indirect stage count (bits 16-18) | no | (none yet) |
| 0x10-0x17 | IND_MTXA/B/C | indirect matrices | no | |
| 0x20-0x21 | SCISSOR | box | ok | every cell |
| 0x22-0x27 | IND_IMASK, TREF indirect (0x27) | | no | |
| 0x28-0x2F | TREF0-7 | map, coord, channel per TEV stage | ok | tev-*, ras |
| 0x30-0x3F | SU_SSIZE/TSIZE | cylindrical wrap, point/line texture offsets | no | |
| 0x40 | PE_ZMODE | enable, function, update | ok | z, zgrad |
| 0x41 | PE_CMODE0 | blend enable, subtract | ok | blend |
| 0x41 | PE_CMODE0 | logic op | no | logic |
| 0x41 | PE_CMODE0 | dither | no | |
| 0x41 | PE_CMODE0 | colour/alpha update, source/destination factors | ok | blend, rgba6-dsta |
| 0x42 | PE_CMODE1 | constant destination alpha | no | rgba6-dsta |
| 0x43 | PE_CONTROL | pixel format (RGB8, RGBA6, Z24), Z format | part | rgba6-* |
| 0x43 | PE_CONTROL | Z compare before texturing | no | |
| 0x45 | PE_DONE | finish | ok | |
| 0x47-0x48 | PE_TOKEN | token | n/a | |
| 0x49-0x4B | copy source, size, destination | | ok | |
| 0x4D | copy stride | | no | |
| 0x4E | copy Y scale | | no | |
| 0x4F-0x51 | clear colour, alpha/red, Z | | ok | |
| 0x52 | PE_COPY | to XFB | ok | |
| 0x52 | PE_COPY | to texture (formats, mipmap, clear) | no | |
| 0x52 | PE_COPY | gamma, clamp, Z/depth source | no | |
| 0x53 | copy filter coefficients | | no | |
| 0x59 | scissor offset | | ok | |
| 0x80-0x83, 0xA0-0xA3 | TX_MODE0 | wrap S/T | ok | wrap |
| 0x80-0x83, 0xA0-0xA3 | TX_MODE0 | mag/min filter incl. mipmap filters | part | filter, mip |
| 0x80-0x83, 0xA0-0xA3 | TX_MODE0 | LOD bias, bias clamp, edge LOD, max anisotropy | no | mip |
| 0x84-0x87, 0xA4-0xA7 | TX_MODE1 | min/max LOD | no | mip |
| 0x88-0x8B, 0xA8-0xAB | TX_IMAGE0 | size, format I4 I8 IA4 IA8 RGB565 RGB5A3 RGBA8 CMPR | ok | texfmt |
| 0x88-0x8B, 0xA8-0xAB | TX_IMAGE0 | formats C4 C8 C14X2, Z formats, GX_TF_A8 | no | texfmt |
| 0x8C-0x93 | TX_IMAGE1/2 | TMEM layout | n/a | |
| 0x94-0x97, 0xB4-0xB7 | TX_IMAGE3 | address | ok | |
| 0x98-0x9B, 0xB8-0xBB | TX_SETIMAGE: TLUT | palette address, format | no | texfmt |
| 0xAF-0xAF etc. | MIPMAP chain | image offsets of levels | no | mip |
| 0xC0-0xDF | TEV_COLOR_ENV/ALPHA_ENV | inputs a-d, op, bias, scale, clamp, destination | ok | tev-cin, tev-ain, tev-cop, tev-aop |
| 0xC0-0xDF | TEV env compare modes (bias 3) | R8, GR16, BGR24, RGB8/A8 | no | tev-ccmp, tev-acmp |
| 0xE0-0xE7 | TEV_REGISTERID | colour registers, 11-bit signed | ok | tev-* |
| 0xE8-0xEC | fog range | | no | |
| 0xEE-0xF1 | FOG_PARAM0-3 | A, B, C, type, projection | no | fog |
| 0xF2 | FOG_COLOR | | no | fog |
| 0xF3 | ALPHA_COMPARE | two compares, four logic ops | ok | acmp, acmp2 |
| 0xF4-0xF5 | ZTEX | depth texture | no | |
| 0xF6-0xFD | TEV_KSEL | konst selects, swap tables | ok | konst, swap |

## CP (command 0x08/0x10..., registers)

| CP | Register | Status | Sweep category |
|---|---|---|---|
| 0x50, 0x60 | VCD low/high: position matrix index, texture matrix indices, position, normal, colours, tex coords (direct, 8-bit and 16-bit index) | ok | posfmt, clrfmt, indexed |
| 0x70-0x7F | VAT A/B/C (counts, component formats, fractions) | ok | posfmt, clrfmt |
| 0x80-0x8F | array bases, strides | ok | indexed |
| 0x20+ | vertex cache invalidate | n/a | |
| draw | primitives: quads, triangles, strips, fans, lines, line strips, points | ok | prim |
| draw | line width and point size (BP 0x22 / SU) | no | prim |
| draw | NBT normals (3 normals per vertex) | no | |

## XF (command 0x10: memory 0x0000-0x0FFF, registers 0x1000-0x1057)

| XF | Register | Status | Sweep category |
|---|---|---|---|
| 0x000 | position matrices, normal matrices (0x400), post matrices (0x500) | ok | proj, texgen |
| 0x600 | lights: colour, attenuation (cos, dist), position, direction, half angle | part | light, spot, lights |
| 0x1000 | error | n/a | |
| 0x1005 | clock, power | n/a | |
| 0x1008 | XF_INVTXSPEC | ok | |
| 0x1009 | NUMCOLORS | ok | |
| 0x100A-0x100D | ambient, material colours | ok | light |
| 0x100E-0x1011 | COLOR0/1, ALPHA0/1 control: material source, lighting, light mask, ambient source, diffuse function, attenuation (spot, specular) | part | light, spot |
| 0x1012 | dual texture transform enable | no | texgen2 |
| 0x1013 | line/point size | no | |
| 0x1018-0x1019 | matrix index A/B | ok | |
| 0x101A-0x101F | viewport | ok | every cell |
| 0x1020-0x1026 | projection, orthographic flag | ok | proj |
| 0x103F | NUMTEXGENS | ok | |
| 0x1040-0x1047 | TEXGEN: type regular, source row, projection | part | texgen |
| 0x1040-0x1047 | TEXGEN: emboss (bump), colour source (SRTG) | no | texgen |
| 0x1050-0x1057 | DUALTEX: post-transform matrix, normalise | no | texgen2 |
