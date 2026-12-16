# WebAssembly

Rust, C, Zig and standalone Emscripten WASI commands run as native code. The command host supports `wasi.thread-spawn` and a separate offscreen `webgpu.h` subset. In the Servo host, a wasm-bindgen radar app shares linear memory with native Rayon workers under COOP and COEP. The coverage bar counts WASI command imports, not browser APIs or instructions.
