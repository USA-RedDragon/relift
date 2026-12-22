# relift-screenfx

ScreenFX is an optional static library with a C ABI (`include/rlsfx.h`). It runs a
screen shader on the runtime's Vulkan device after the game picture is rendered but before
overlays are drawn. The signed `toolchain-rustlib-screenfx-v*` stream is independent of the
CLI and runtime streams; [RELEASE](RELEASE) pins the compatible version. It packages Linux,
macOS and Windows on x86-64 and ARM64, and Android and iOS on ARM64. Apple builds use
MoltenVK; the iOS archive targets physical devices, not the simulator.

Run `relift-launcher --install-screenfx` to consent to the native archive download without
opening a window. Append `--target android-arm64` (or another supported target, such as
`ios-arm64`) to install for a cross-build. The launcher uses its standard component directory
and the signed release catalog. The downloader checks the archive and notice before
installing. The launcher's build worker supplies `RELIFT_SCREENFX_COMPONENT` only for a
verified cache entry matching the pin and build target.
There is no new launcher or in-game control. Install before building or rebuild an existing
game after installation: the archive is statically linked, not loaded into an existing
executable. An ordinary build without the component has no ScreenFX.

With a ScreenFX-enabled build, launch it with `RELIFT_SCREEN_SHADER=relift:scanlines`, or
set `picture.screen_shader` in the settings registry. Empty disables the filter (the default).
`relift:<name>` selects one of the [bundled looks](looks/README.md). A preset path can be
absolute or relative to `screen-shaders/` in relift's data folder (`~/.local/share/relift/`
on Linux unless `XDG_DATA_HOME` is set), for example `crt/crt-lottes.slangp`. Keep passes,
textures and includes in their original relative locations. A standalone `.slang` runs as
one nearest-sampled viewport pass. Use a preset to specify other sampling, multiple passes,
LUTs, scale types, aliases and parameter overrides. History and feedback persist across
draws until the preset or picture size changes. A load failure leaves the unfiltered
picture visible.
Only load shaders from sources you trust: preset paths can reference files outside the folder
and shader code runs on the GPU.

## Third-party code in this library

The library links [librashader](https://github.com/SnowflakePowered/librashader) 0.12.1 unmodified
(the `librashader*` crates, licensed `MPL-2.0 OR GPL-3.0-only`; relift uses them under MPL-2.0). Its
source code is available from crates.io and from its repository above; MPL-2.0 section 3.2 asks every
binary distribution to say so, and this notice does. Its dependencies linked into the library are
under permissive licenses (glslang, SPIRV-Cross, ash, gpu-allocator, naga and others) except persy
and smartstring (MPL-2.0, unmodified, same terms). See [NOTICE](NOTICE) for source links.
`cargo tree` in this folder lists the dependency graph.

## Tests

`cargo test --release` (with `RELIFT_VK_DEVICE=llvmpipe` for the software device) runs the fixtures in
`tests/fixtures` (MIT, written for relift). It checks a known two-pass LUT result, a changing
five-frame input with feedback, history, aliases, per-axis scales and a `#reference` parameter
override, standalone files, error reporting, and reconstruction of a diagonal by each built-in.

To measure just the filter chain with Vulkan timestamps, set `RLSFX_INPUT` to a raw
240×160 RGBA8 picture and run `cargo test --release --test render benchmark_presets -- --ignored --nocapture`.
The output is 720×480. The test drops 24 warm-up draws, then reports the median and 95th
percentile of 120 draws per preset, excluding input upload and output readback. These are
isolated GPU times, not a game's frame times.
