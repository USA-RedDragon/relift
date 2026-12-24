# PSP test data

`hello.c`, `kernel.c` and `files.c` are relift's own fixtures (MIT, like the
rest of relift). Each `.prx` is the build of its `.c`, a plain (unencrypted)
relocatable module; each `.expected` is what it prints. `kernel` covers threads
(priorities, start arguments, sleep and wakeup, delays, waiting for a thread's
end), semaphores, event flags, callbacks run by a CB wait, memory blocks of the
user partition and the system clock; `files` reads, seeks, lists and stats files
of a tree mounted as `ms0:`, `umd0:` and `disc0:` and writes one through
`host0:` (`tests/run.rs` builds the tree).

Toolchain: pspdev psp-gcc 15.2.0 with binutils 2.44 (Allegrex branch) and
PSPSDK 6958d673dc3f (2026-12-03). With `PSPDEV` pointing at it and
`$PSPDEV/bin` on `PATH`, `S=$PSPDEV/psp/sdk`:

```sh
psp-gcc -Os -G0 -Wall -D_PSP_FW_VERSION=600 -I$S/include -nostdlib -nostartfiles \
  -Wl,-q,-T$S/lib/linkfile.prx -Wl,-zmax-page-size=128 -L$S/lib \
  hello.c $S/lib/prxexports.o -lpspmodinfo -lpspuser -lpspkernel -lgcc -o hello.elf
psp-fixup-imports hello.elf
psp-prxgen hello.elf hello.prx
```

`kernel.prx` and `files.prx` are built the same way with
`-fno-builtin -fno-tree-loop-distribute-patterns` added (so the compiler emits
no calls to the firmware's `strlen` or `memset`), with `kernel.c` or `files.c`
for `hello.c`.

SHA-256:

- `hello.prx`: `5f8f20f1b60504429aa109f7a27bdba0ac48432b04c77a06f02e5ddf5bc79433`
- `kernel.prx`: `aeab7ec65d006ee03af2817b0eb690502a519f7fb9275def92deada0a105d6d5`
- `files.prx`: `d285ee0b11b10e906452e6d2eb1770a8fe96ae525b598030a2dbf12b6b1a499f`
