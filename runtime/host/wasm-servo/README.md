# Servo host for lifted wasm-bindgen modules

This separate Cargo workspace selects the patched Servo crates without bringing a browser into the tool or its normal guest builds. When embedding as a dependency, copy the `[patch.crates-io]` section to the consuming workspace root and adjust paths. Patches on a dependency manifest alone do not apply.

## Contract

This adapter runs **trusted packages only** in a dedicated process. Do not install it in a browser, allow navigation to arbitrary content, or load scripts from untrusted sources. The embedder is responsible for all executable content, including workers and frames. Isolation is not authorization to run native code.

1. Run `python3 prepare.py input_bg.wasm input.js package` on the wasm-bindgen `--target web` outputs, with WABT `wasm-objdump` on PATH. Preserve the rest of the package (including snippets). `imp.h` is a build input, not a web asset. The script adapts the sync and async initializers and handles Servo 0.9 GPU upload and layout limitations.
2. Compile `bridge.c` with the generated directory, `runtime/core/include`, `runtime/cpus/wasm` and `runtime/cpus/wasm/include` on the include path. Link with `runtime/cpus/wasm/wasm.c`, the matching relift objects (`m_module`), pthread and libm. Do not link a second set of import stubs. The linker must resolve `bridge_run` for the embedding executable.
3. Call `relift_servo_host::install()` once before constructing Servo. Serve the package in a secure context with `Cross-Origin-Opener-Policy: same-origin` and `Cross-Origin-Embedder-Policy: require-corp` or `credentialless`. Serve the worker scripts with compatible COEP. No hostname selects these policies.

The engine owns a stable shared memory allocation. Each JS invocation roots the participating typed arrays. Native instances share growth state by opaque module token and base address, not by copying bytes. The engine handles wait and notify for both JS and lifted code. Exported memory cannot be replaced while workers use it.

## Limits

Linux host; one active instance per script thread, one shared memory, a live creator during worker attachment, wasm-bindgen externrefs in table 1 and TLS base in global 1. The module token is not a branded WebAssembly.Module. This is a host library, not a new `relift run` mode. The vendored isolation work covers top-level documents and same-process dedicated workers, not full COOP group switching for navigation with a live opener or cross-site iframe delegation. Do not use this build as a general security boundary.
