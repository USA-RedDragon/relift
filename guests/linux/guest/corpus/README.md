# Linux guest corpus

Programs built from the C and C++ in this folder, run on real arm64 Linux
to record what a program prints and returns, and then lifted by relift and
run again to compare.

Each folder is one program: `main.c` (or `main.cpp`, built with `zig c++`),
and optionally

- `args`: one argument per line, after the program name; a blank line is an
  empty argument.
- `env`: one `NAME=value` per line, added to the environment.
- `variants`: extra build variants, one per line. Every program builds as
  `static` (`-O2`, fixed addresses); `pie` is a static-PIE build.
- `expected.stdout` and `expected.exit`: what real arm64 Linux gave, written
  by `record.sh`.

`build.sh <out-dir>` builds every program for aarch64 with musl, static
(`zig cc -target aarch64-linux-musl -static`), as `<out-dir>/<name>.<variant>`.
With `AARCH64_GCC=aarch64-linux-gnu-gcc` set, `build.sh` also builds every program
with that compiler, statically against glibc, as `<name>.gnu`; they use the
same expected answers.
A program with a `dynamic_only` file is built dynamically only (it needs a
shared library, `dlopen` or the program interpreter); with a `lib.c` or
`lib.cpp` its shared library `lib<name>.so` is built beside it and the
program finds it through `$ORIGIN`; a `dlopen` file says the program loads
the library by name instead of linking it. Every `<name>.dyn` is the same
program linked against glibc's shared libraries, built with
`aarch64-linux-gnu-gcc`; `ONLY_DYNAMIC=1` skips the musl builds. `check.sh`
imports a `.dyn` with the sysroot of that compiler (`SYSROOT` overrides it).
`verify_dyn.sh <out-dir>` runs each `.dyn` build on the device, through the
sysroot's loader pushed with it, and compares with the recorded output.
`record.sh <out-dir> [name...]` pushes each named (default: every) `static` build to the shared arm64 test
device in its own folder under `/data/local/tmp/relift-elf`, runs it and
writes the two expected files; it takes the lock `RELIFT_ADB_LOCK` names (default: a file under
`$XDG_RUNTIME_DIR` or the output directory) around every use of the
device, picks the device with `ANDROID_SERIAL`, and removes what it pushed. `run.sh <out-dir> <name> <variant>`
runs one build under `qemu-aarch64` when that is installed.

An `etc` directory holds the system configuration the program reads
(`nsswitch.conf`, `passwd`, `group`, `hosts`): `check.sh` imports the
program with a sysroot that has it, and `record.sh` runs the program on the
device in a root directory (`chroot`) that holds the same files and the
libraries, since glibc reads these at fixed paths; `verify_dyn.sh` skips
such programs.

A `gconv` file marks a program that loads glibc's iconv plugins: the device
runs it with `GCONV_PATH` pointing at the sysroot's `gconv` directory pushed
beside it, and relift imports the plugin directory glibc spells with the
program's libraries.

## i386

`TARGET=x86-linux-musl sh build.sh <out-dir>` builds the same programs for
i386 (`zig cc -target x86-linux-musl -static`; Go with `GOARCH=386`), skipping
those with an `aarch64_only` file (they use arm64 registers or assembly) and
adding those with an `i386_only` file (`i386_tls`, `i386_signals`, `i386_atomics`,
`i386_threads`, `i386_int80_sysenter`, `i386_lfs`; an `x86_only` file adds a program to i386 and x86-64 and skips it for arm64: `x87_top`). `TARGET=x86-linux-musl sh
record.sh <out-dir>` runs each build natively, since this PC's kernel runs
32-bit programs, and writes `expected.i386.stdout` and `expected.i386.exit`;
`check.sh` with the same `TARGET` compares against those. The aarch64
expected files are never touched.

## x86-64

`TARGET=x86_64-linux-musl sh build.sh <out-dir>` builds the same programs for
x86-64 (`zig cc -target x86_64-linux-musl -static`; Go with `GOARCH=amd64`),
skipping those with an `aarch64_only` or `i386_only` file and adding those
with an `x86_64_only` file (`x86_64_syscall`, `x86_64_signals`: the `syscall`
instruction with six arguments and its clobbers, arch_prctl and the FS and GS
bases, and the rt signal frame with the FP state). `sh record_x64.sh
<out-dir>` runs each build natively, since this PC is an x86-64 machine, and
writes `expected.x86_64.stdout` and `expected.x86_64.exit`; `check.sh` with
the same `TARGET` compares against those. The other architectures' expected
files are never touched.

## 32-bit PowerPC

`TARGET=powerpc-linux-musleabihf sh build.sh <out-dir>` builds the C and C++
programs for big-endian 32-bit PowerPC: a `.static`, the `pie` variants as
static PIE, and a `.dyn` of each (zig has no libc for `powerpc-linux-musl`;
the `musleabihf` triple is the same musl ABI). Go has no 32-bit PowerPC port.
`SYSROOT=<root> sh record_ppc.sh <out-dir>` runs each build once under
`qemu-ppc` (its default CPU is the 750 the lifter targets), the `.dyn` ones
through the loader of `<root>`, a musl 1.2.6 built with zig, and writes
`expected.ppc.stdout` and `expected.ppc.exit`, plus `expected.ppc.dyn.stdout`
where a `.dyn` prints something else. `check.sh` with the same `TARGET`
compares against those and never runs qemu.

`TARGET=arm-linux-musleabi sh build.sh <out-dir>` builds the C and C++
programs for 32-bit Arm EABI soft-float (armel) with `-mcpu=mpcore -marm`,
the ARMv6K ARM11 MPCore the lifter targets: a `.static` and the `pie`
variants. `sh record_arm.sh <out-dir>` runs each build once under
`qemu-arm -cpu arm11mpcore` and writes `expected.arm.stdout` and
`expected.arm.exit`; `check.sh` with the same `TARGET` compares against those
and never runs qemu. The recorded files came from qemu-arm 11.1.2 (the
unmodified distribution binary) on the build host `downstairs`, over builds
made with zig 0.17.1.

A `ppc_no_dyn` file keeps a program out of the `.dyn` builds, with the
reason in it:

- `iconv_plugins` and `nss_files` test glibc's gconv modules and NSS files,
  which a musl root does not have.
- `cxx_throw_lib` throws across a library and the program, which needs one
  shared C++ runtime. zig 0.17.1 builds libc++, libc++abi and libunwind only
  as static archives compiled with hidden visibility (every defined global
  in its ppc32 libc++abi.a and libunwind.a is hidden but twelve weak ones),
  so a shared runtime cannot be made from them: each module gets its own,
  and the throw ends in std::terminate even under qemu. It needs libc++
  built from source with default visibility.

`processes.dyn` is checked against the static build's recording: qemu drops
its `QEMU_*` variables from the guest's environment, so the children the
program `exec`s cannot find the loader under qemu without a system-wide
`/lib/ld-musl-powerpc.so.1`.
