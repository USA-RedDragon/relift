# Patches

`llvm-01-yowasp-wasi.patch` is commit 97196c8e of github.com/YoWASP/llvm-project
(branch llvmorg-22.1.0+wasm), by Catherine (whitequark), Apache-2.0 with LLVM
exceptions like LLVM itself. It guards the POSIX calls WASI lacks (signals,
sockets, fork and exec, setjmp, getpwnam, rlimit) behind `__wasi__` and adds a
`HAVE_SETJMP` probe. It applies cleanly to LLVM 22.1.8 (checked with patch
--dry-run). It is the only patch: nothing of relift's own is carried.
Drop it once upstream LLVM builds for WASI unpatched.

`llvm-02-wasi-close-errno.patch` fixes a bug in the first patch: its WASI
branch of `Process::SafelyCloseFileDescriptor` returns `errno` even when
`close` succeeded, so a stale errno turned a good output file into a fatal
"IO failure on output stream" (seen on any object that follows a failed
probe call). It applies after patch 01; send it to YoWASP upstream.
