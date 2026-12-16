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
