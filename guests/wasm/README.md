# WebAssembly commands

Import a core module with `relift import program.wasm` in an empty project.
`relift run -- --wasi-dir=/work=./data --wasi-env=OUTPUT=/work/count -- '/work/input file'`
passes the explicit preopen and environment variable to WASI preview 1 and
one argument to `_start`'s libc. Without those flags the command gets standard
streams but no preopens or environment. This is native code, not a sandbox.

`relift build` produces a host executable. For standalone cross commands use
`relift build --target windows-x64` or `--target macos-arm64` with Zig, or
`--target android-arm64` / `--target android-x64` with the Android NDK.
The printed output is the command itself (a PIE on Android, not an APK).
Run it on the destination with the same flags, omitting `relift run --`.
Cross commands do not need a window system, game assets or mobile UI.

Set `RELIFT_WASM_CROSS` to a target above when running
`cargo test -p relift --test e2e_wasm` to cross-compile the line counter and
thread test in addition to executing them locally. These checks use Zig and
wabt's `wat2wasm` to create the input modules.

## Offscreen WebGPU (Linux test path)

Use the header and library together: `runtime/third_party/wgpu-native/RELIFT.md`
pins wgpu-native v29.0.1.1 and its matching `webgpu.h`. Build that static
library in a separate target directory, then, from the repository root:

```sh
export RELIFT_WGPU_NATIVE=/absolute/path/to/libwgpu_native.a
cargo test -p relift --test e2e_wasm webgpu_triangle_readback
zig cc -target wasm32-wasi -Os -g0 -Iruntime/third_party/wgpu-native/ffi/webgpu-headers \
    runtime/guests/wasm/tests/triangle.c -o triangle.wasm
mkdir triangle && cd triangle
relift import ../triangle.wasm
relift run -- --wasi-dir=/out=.
```

The fixture draws from vertex indices in WGSL and copies a 64x64 RGBA8
texture to a readback buffer. Its WASI output is `triangle.rgba`, tightly
packed, top row first. No JS, window or presentation surface is involved.

The accepted imports are exactly the `env.wgpu*` wasm32 C signatures in
`relift/src/wasm.rs::gpu_import`. Link directly against those imports as the
fixture does. No emulation of Emdawnwebgpu's internal JavaScript calls, old
Emscripten header revisions or minified imports. `wasi:webgpu` is a WIT
resource interface, **not** a module name alias for these functions.

This slice supports one instance and device, default adapter/device requests,
spontaneous callbacks (empty diagnostic string), a single color target,
no bindings or vertex buffers, and one command buffer per submit. A blocking
poll drives map-read completion. Mapped reads copy into fresh linear memory;
the module must allow growth. Objects live until command exit, up to 255
handles. No worker threads, release imports or long-running render loop.
Unsupported descriptors may trap, and invalid GPU usage can terminate the
process in the native library. Only run trusted programs.
