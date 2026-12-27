# WebAssembly commands and web apps

relift validates a binary wasm32 core module, lifts its functions to C and
compiles them ahead of time. Choose the host by the imports the module needs:

| Input | Host |
|---|---|
| Rust, C or Zig WASI Preview 1 command, including standalone Emscripten WASI | `relift import` and `relift run` |
| WASI threads command | Same CLI, with shared `env.memory`, `wasi.thread-spawn(i32) -> i32` and an exported `wasi_thread_start(i32, i32)` |
| Offscreen `webgpu.h` command | Linux command host with direct `env.wgpu*` imports and unshared memory |
| Trusted wasm-bindgen `--target web` package | [Servo embedder](../../runtime/host/wasm-servo/README.md), not the command launcher |

The validator accepts WebAssembly 2.0 plus threads. It rejects memory64,
multiple memories, tail calls, GC and exception handling. A validated operator
without a lift still fails the build. Convert `.wat` to `.wasm` first.
[WASI 0.2 components](COMPONENTS.md), arbitrary JavaScript imports and
Emscripten's JS-runtime pthread ABI are not command inputs.

## Fixed-width SIMD conformance

The fixed-width SIMD operators use WebAssembly's lane order and mask
semantics. Floating-point arithmetic emits a deterministic canonical NaN
where the specification permits one; bitwise float operations, lane
transfers and pseudo-minimum/maximum preserve the specified operand bits.
Native callers pass a `v128` as two consecutive `uint64_t` words, low word
first; scalar arguments and results still occupy one word each.

Convert the `simd_*.wast` files from the
[WebAssembly testsuite pin](https://github.com/WebAssembly/testsuite/tree/65da18cc90a8c19d33665ca7d6dd778778d87a51)
with `wast2json`, each into its own directory (`simd_splat/simd_splat.json`,
for example). Set `RELIFT_WASM_SPEC` to the parent directory,
`RELIFT_WASM_FILES` to the comma-separated names and
`RELIFT_WASM_SIMD_COVERAGE=1` to require at least one successful
straight-line execution per fixed-width SIMD operator. Run
`cargo test -p relift-wasm --test spec -- --nocapture`.

## wasm-bindgen and Servo

Vendored Servo runs the package's JavaScript glue and Web APIs, not the
lifted module. Use a secure context and serve the document with these headers:

```http
Cross-Origin-Opener-Policy: same-origin
Cross-Origin-Embedder-Policy: require-corp
```

`credentialless` also works in place of `require-corp`. Serve dedicated worker
scripts with compatible COEP. The isolated page and its same-process workers
share the engine's `WebAssembly.Memory` backing store with the native code.
The radar app ran its Rayon pool on eight native workers. Without isolation
headers, the page cannot start this shared-memory path. A cross-origin CORS
fetch still needs a valid CORS response; it does not also need CORP.

The lifted radar job is slower than native Rust. On Linux x86-64 at
`71df7e3ea`, both versions produced identical 2048 x 2048 KLOT pixels with
an eight-thread pool. A QEMU instruction trace counted 388 million instructions
in the lifted projection routine versus 132 million in native Rust for the
same 34,046 calls, excluding callees. These counts do not measure browser
startup or frame presentation.

This is a Linux embedding library for trusted content. Isolation does not
authorize native code. Servo does not yet switch browsing context groups for
a live opener or delegate isolation to cross-site frames here. CEF is not
used: the host needs direct access to the engine's shared backing store and
wait/notify operations. See the [host contract](../../runtime/host/wasm-servo/README.md)
for packaging and lifetime restrictions.

## WASI commands

Import a core module with `relift import program.wasm` in an empty project.
`relift run -- --wasi-dir=/work=./data --wasi-env=OUTPUT=/work/count -- '/work/input file'`
passes the explicit preopen and environment variable to WASI preview 1 and
one argument to `_start`'s libc. Without those flags the command gets standard
streams but no preopens or environment. This is native code, not a sandbox.

Add `--wasi-listen=PORT` for a TCP listening socket or `--wasi-connect=PORT`
for a TCP connection. Both use IPv4 loopback (`127.0.0.1`) by default. An
explicit `IP:PORT` chooses another numeric IPv4 address; no socket is opened
by default. Socket descriptors follow directory preopens in option order,
starting at fd 3 when no directories are preopened. Like the other host
options, these must precede guest arguments or the `--` separator.

`relift build` produces a host executable. For standalone cross commands use
`relift build --target windows-x64`, `--target windows-arm64` or
`--target macos-arm64` with Zig, or
`--target android-arm64` / `--target android-x64` with the Android NDK.
The printed output is the command itself (a PIE on Android, not an APK).
Run it on the destination with the same flags, omitting `relift run --`.
Cross commands do not need a window system, game assets or mobile UI.

Set `RELIFT_WASM_CROSS` to a target above when running
`cargo test -p relift --test e2e_wasm` to cross-compile the line counter and
thread test in addition to executing them locally. These checks use Zig and
wabt's `wat2wasm` to create the input modules.

## Emscripten standalone commands

Tested with emcc 6.0.13-git (e13ee988) on Linux. With `relift`, `emcc`,
`wasm-objdump` and clang on PATH, run from the repository root:

```sh
sh runtime/guests/wasm/tests/emcc.sh emcc-results
```

Use a new output directory. The file test passes a spaced argument, checks
that PATH was not inherited, and expects exit 12 without a preopen and 37
with an explicit preopen and OUTPUT. Standalone libc's `__syscall_openat`
only handles standard streams. Even with `-sSTANDALONE_WASM -sPURE_WASI`,
ordinary `fopen` on a file may therefore fail without calling the host.
The fixtures use `<wasi/api.h>`'s `__wasi_path_open` with a path relative to
their single preopen (fd 3), then `fdopen` for standard I/O.

The pthread check is a **negative** import test. `-pthread` imports shared
`env.memory`, but calls `env.__pthread_create_js(i32,i32,i32,i32) -> i32`
with JS mailbox and main-thread helpers, not `wasi.thread-spawn(i32) -> i32`.
There is no compatible rename. Use a WASI threads toolchain for that ABI.

Set `RELIFT_WGPU_NATIVE` as below to include the GPU test (needs Python 3).
Emscripten fetches its pinned Emdawn port on first use (v20260423.175430
in the tested release). Use the **header at compile time only**:

```sh
emcc -Os --use-port=emdawnwebgpu -c runtime/guests/wasm/tests/triangle.c -o triangle.o
emcc -Os -sSTANDALONE_WASM -sPURE_WASI triangle.o -o triangle.wasm
```

The fixture declares direct `env.wgpu*` imports. Linking the port with
`em++ --use-port=emdawnwebgpu` instead pulls in internal `env.emwgpu*`
helpers such as `emwgpuDelete`, rejected at import. The test checks the
colors and coverage in `emcc-results/triangle/triangle.rgba`.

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
