# Relink relift's AppImage type-2 runtime (20251108-r2)

This kit corresponds to the two `runtime-*` release assets, not to binaries published by AppImage upstream. It contains the pinned source archives, Alpine build recipes and musl patches, actual Alpine APK inputs for offline reuse, recipe, static archives, and machine objects. `objects/<arch>/libfuse-objects/` contains all unstripped input object files of the LGPL-2.1-or-later libfuse (3.15.0); `objects/<arch>/lib/libfuse3.a` is the matching archive. The remaining link inputs include the relift-built type-2 `runtime.o`, link script, musl CRT and libc, and the squashfuse, secure mimalloc2, zlib and zstd archives. `recipe/link.sh` is the exact link command and post-link ELF identification step. No discarded `.debug` file is needed to relink.

1. Download the kit and both stubs. Run `sha256sum --check --strict SHA256SUMS` from the release directory after downloading the other listed assets. Extract the kit in a new directory.
2. On a Linux x86-64 host with rootless Podman, download `https://ziglang.org/download/0.17.1/zig-x86_64-linux-0.17.1.tar.xz`, verify its SHA-256 against `recipe/pins.env`, and extract it. Rootless Podman pulls only the linux/amd64 Alpine manifest digest in that same file and then runs with networking disabled.
3. Extract `source/fuse-3.15.0.tar.xz`, and replace `fuse-3.15.0/lib/mount.c` with `source/libfuse-AppImage-mount.c`. That file is the upstream type2-runtime's supplied libfuse patch applied to the pinned libfuse 3.15.0. Make your changes in this already-patched tree.
4. Run `bash recipe/relink.sh x86_64 objects/x86_64 fuse-3.15.0 /absolute/path/to/zig-x86_64-linux-0.17.1 relinked-x64`. Use `aarch64` and `objects/aarch64` for an ARM64 runtime; both builds run on the same x86-64 machine. The output directory must not already exist. `relink.sh` builds the modified libfuse and links it with the other published input objects. No source other than libfuse is rebuilt. `FUSE_ARCHIVE` in `recipe/link.sh` allows a directly supplied compatible archive if you compile it yourself. The release test proves that unchanged source produces the original stub byte for byte and that a one-line libfuse change reaches a working replacement stub.
5. To replace a stub without rebuilding the payload, read the old offset, then append the original SquashFS after the new stub. A different runtime can have a different length; do not overwrite the old stub in place. This does not preserve update information or signatures in the original ELF; verify the original release before replacing the stub. On the original AppImage's architecture, inspect the result with `--appimage-offset` and `--appimage-extract` before running it.

```sh
original=./original.AppImage
replacement=./relinked-x64/runtime-x86_64
result=./custom.AppImage
offset=$("$original" --appimage-offset) || exit
case $offset in ''|*[!0-9]*) exit 1 ;; esac
(set -o noclobber; { cat "$replacement" && tail -c "+$((offset + 1))" "$original"; } > "$result") || exit
chmod a+x "$result"
```

The runtime build uses Zig 0.17.1's Clang/LLD with baseline CPU targets, no build ID, stable archive operations, fixed source-date epoch and mapped build paths. musl uses the historical Alpine 1.2.5-r9 source recipe's patches. zlib 1.3.1 and zstd 1.5.6 (decompression only) are pinned source builds. The matching historical development/static APKs were not available on the maintained Alpine mirrors; the results are not copies of their historical archives. Alpine's `mimalloc2-dev` 2.1.7-r0 supplies the secure static archive. AArch64 additionally links Zig's MIT compiler runtime for the target's quad-precision operations. Its archive, source and license are included.

To rebuild from the checkout, run `bash scripts/toolchain/appimage-runtime/verify.sh "$PWD/new-release"` on x86-64 Linux with rootless Podman, Bash, Python 3.12+, curl, and GNU coreutils/tar. qemu-aarch64 is optional for the ARM execution check. Input URLs pin the exact filename/version and SHA-256 rather than resolving a moving Alpine repository index. `APPIMAGE_INPUT_SEED=/absolute/path/to/verified-mirror` accepts an offline seed in the same layout: `source/`, `apks/{x86_64,aarch64}/`, and the Zig tarball at the root. Every reused file is rehashed. The source offer contains corresponding source and the linked mimalloc APKs; it does not redistribute unrelated host utilities. Save the exact `apks.lock` inputs in an internal mirror before any are retired if rebuilding from source over time is required. Relinking from the kit needs none of the APKs.
