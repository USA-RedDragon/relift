# In-browser C toolchain

clang, wasm-ld and a wasm32-wasip1 sysroot, built from LLVM source as
WebAssembly modules, so the browser launcher compiles lifted C to wasm in a
page (Worker) or under Node or Wasmtime.

- `pins.env` is the only version file: LLVM 22.1.8 (the clang inside the zig
  pinned in `scripts/ci/lib.sh`, 0.17.1, so the browser and native builds use
  the same compiler front end), wasi-libc at the wasi-sdk-34 commit, each with
  its sha256.
- `build.sh WORKDIR [STAGE...]` builds, resumable per stage: `fetch`, `native`
  (bootstrap clang, lld and tablegen), `sysroot` (compiler-rt builtins and
  wasi-libc), `libcxx` (to link clang itself), `wasm` (clang and lld as
  wasm32-wasip1), `pack`. The host needs only a C++17 compiler, cmake, ninja,
  python3, curl, tar, xz and zstd. The 24-core measurements are in the commit
  that added this file.
- `patches/` carries one upstream-derived patch and one fix (see its README).
- `prove.sh` compiles the C relift writes for a Game Boy program and links it
  with relift's wasm runtime using the packed toolchain under Node;
  `frames-compare.py` runs the result and a natively built wasm program through
  the frame channel in Wasmtime and requires every frame to match.
  `smoke.sh` is the small CI check.
- `.github/workflows/llvm-wasm.yaml` runs only when this directory changes, or
  by hand, and can draft a Release of its own.

## Archive

`relift-llvm-wasm-<llvm>-r<revision>.tar.zst`. The release adds the launcher's
`manifest.json` and `SHA256SUMS` (`scripts/ci/release_manifest.py`); the file
list below is the archive's own, inside it. One directory, `relift-llvm-wasm/`:

    manifest.json   version, llvm, wasi_libc, target, clang, wasm_ld, sysroot,
                    resource_dir, files[{path,size,sha256}] sorted by path
    bin/clang.wasm  bin/wasm-ld.wasm
    sysroot/        wasi-libc headers and libraries for wasm32-wasip1
    resource/       clang's headers and libclang_rt.builtins.a
    LICENSE-LLVM.TXT

Run the modules under WASI with the toolchain directory preopened as `/tc`
and the work directory as `/w` and as `.`; `clang.wasm` takes the usual driver
flags (`--target=wasm32-wasip1 --sysroot=/tc/sysroot -resource-dir /tc/resource`)
and compiles in-process.
