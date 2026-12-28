# dav1d configuration

These headers correspond to dav1d 1.6.0, with both bit depths enabled and
logging, tools and assembly debugging disabled. The plain C configuration
(`config.h`) does not use run-time CPU detection. `RELIFT_DAV1D_ASM=off`
selects it on any target. C and assembly decode to the same pictures.

| Build target | Assembly configuration |
| --- | --- |
| x86-64 Linux, Android | `x86_64/`, NASM `elf64` |
| x86-64 macOS | `x86_64/`, NASM `macho64` with a symbol prefix |
| x86-64 Windows | `x86_64/`, NASM `win64` |
| AArch64 Linux, Android | `aarch64/`, GNU-style assembly via the target C compiler |
| AArch64 macOS, iOS device and simulator, Windows | Plain C |

The x86-64 configuration requires NASM 2.14 or later. `src/x86/cpu.c`
selects SSE, AVX2 and AVX-512 dispatch as supported by the CPU. On AArch64,
`src/arm/cpu.c` uses `getauxval` to select NEON, dot product, i8mm and SVE
paths. Neither architecture raises the baseline CPU requirements.

The decoder uses C11 atomics (including pointer-width atomics in the task
scheduler). It still uses pthreads or the upstream Windows thread shim.
No new external library is needed. The library does not use the upstream
`HAVE_SIGACTION` probe, which is for the dav1d command-line tool.

`relift build` uses the sources from the checksum-pinned archive (cached by
version), and compiles bit-depth templates for 8 and 16 bits. See `NOTICE`
for the upstream BSD-2-Clause license.
