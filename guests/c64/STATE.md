# Commodore 64

## Runs now

`relift import` takes a PRG, P00, T64 (first file), D64 (first PRG) or type 0 CRT; `relift build` discovers and lifts the user's KERNAL and BASIC with the program (`analyze`, `guest`), links the run loop (`runtime/guests/c64/run`) and `relift run` starts it. Tests: `relift/tests/e2e_c64.rs` (synthetic ROMs only).

- Firmware is the user's. `[game]` of `relift.toml` names `kernal` (8192 bytes), `basic` (8192) and `chargen` (4096) files, with optional `kernal_sha256`, `basic_sha256`, `chargen_sha256` pins; they are copied into the import directory like the game and never shipped. A build without a KERNAL (outside Ultimax) stops with a message; a program also needs BASIC. `model = "ntsc"` selects NTSC (PAL is the default).
- The machine powers on with the ROM buffers and runs from RESET through the lifted KERNAL.
- A program is started once BASIC's pointers show the BASIC reset is done and 30 frames have passed: it is copied into RAM as LOAD leaves it, `$AE/$AF` is set to its end, a program at `$0801` also gets `$2D/$2E`, `$2F/$30`, `$31/$32` set to its end and `RUN` is typed into the keyboard buffer (`$0277`, `$C6`); any other load address gets `SYS <address>` typed instead. This is the interim for disks and tapes: until the 1541 exists a D64's first PRG, and a T64's first file, are placed in RAM the way `LOAD"*",8,1` would leave them.
- A type 0 cartridge is inserted at power on; the KERNAL's own reset starts it through the `CBM80` signature, so nothing is injected.
- VIC-II frames (384x272 PAL, 384x247 NTSC) go to the window with the chip's palette; SID samples go to the audio ring at 44.1 kHz; the keyboard matrix (with Shift for cursor up/left and the even function keys), RESTORE and both joysticks come from relift's input ports (`keyboard`, `joy1`, `joy2`).
- `--headless --frames N [--dump FILE] [--no-audio]`: stops after N frames and prints `frames N hash H`; `--dump` writes the last frame (width, height, colour index per pixel).
- A computed transfer discovery cannot resolve, and a jump to code nobody lifted, stop with the core's missed-code report; nothing is interpreted. Misses discovery found are in `unresolved.txt` of the build.

## Does not run yet

- The 1541 drive: no disk access by the machine, no fast loaders, no saves to disk.
- The datasette: TAP and tape loading.
- CRT types above 0 (banked and freezer cartridges), and G64.
- Mods, saves, the menu, packaging checks, settings for the machine (model, CPU variant, SID model).
- Default ROMs: none is shipped or selected. Pascual's BASIC/KERNAL is a replacement candidate gated on a compatibility sweep; it is not the user-supplied firmware path.
- The PLA routing and SID model remain partial with respect to real hardware. The PLA equation tests validate the published model, not a physical chip. SID combined-waveform and analog fidelity are not established; this stage does not modify either chip model.
- Discovery of the stock KERNAL's table-copied RAM vectors is not checked against real ROMs here.
