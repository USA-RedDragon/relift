# PS4 C runtime

On Linux x86-64, run `bash scripts/toolchain/ps4-runtime/verify.sh NEW-DIRECTORY [SOURCE-CACHE]`. Prerequisites: Bash, GNU make, tar, gzip, xz, awk, coreutils, curl and Python 3.10+. No SDK, host libc headers or installed cross compiler are required to build these archives. Two one-job builds check `SHA256SUMS` and ordered member digests. Output: `NEW-DIRECTORY/dist`. The PS4 host build uses the verified archives in that directory, not prebuilt SDK runtime libraries.

The recipe fetches the official Zig 0.17.1 archive into `${PS4_ZIG_CACHE:-${XDG_CACHE_HOME:-$HOME/.cache}/relift/ps4-zig}` under its SHA-256 filename if missing, verifies the pin in `pins.env` on every build, and uses only tools extracted from that archive. For offline builds, seed that cache with the verified archive. If Zig is first found on `PATH` but its executable differs from the pinned one, the build fails; remove that Zig from `PATH` or put the official version ahead of it. The build installs nothing system-wide.

The musl configure target is `x86_64-scei-ps4`, not Clang's driver triple. OpenOrbis configures a Linux x86-64 compiler with its PS4 headers; `-fshort-wchar` enforces the fork ABI. The unwinder uses the same headers, PIC and bare-metal defines. Compiler-rt uses the PS4 driver target and no default includes. The 157 builtins formerly appended to SDK libc are a separate last-resort archive. LLVM renamed `cpu_model.c` to `cpu_model/x86.c`.

To reproduce offline, check the release `SHA256SUMS`, extract `ps4-runtime-sources.tar.gz` into a fresh directory and run there:

```sh
sha256sum -c ../SOURCES.sha256
mkdir musl
tar -xf openorbis-musl-*.tar.gz --strip-components=1 -C musl
bash recipe/compile.sh
source recipe/pins.env
python3 -IB recipe/notices.py . "$MUSL" "$UNWIND" musl/lib/ps4-runtime-NOTICES.txt
(cd musl/lib && sha256sum -c ../../recipe/SHA256SUMS)
```

Source hashes cover the original fork tar, exact LLVM fork files, compiler-rt inputs and recipe. `pins.env` records original archive hashes and URLs. This script stages locally and publishes nothing. Hardware validation remains separate.
