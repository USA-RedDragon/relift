# PSP test data

`hello.c` is relift's own fixture (MIT, like the rest of relift). `hello.prx` is
its build, a plain (unencrypted) relocatable module; `hello.expected` is what it
prints.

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

SHA-256 of `hello.prx`: `5f8f20f1b60504429aa109f7a27bdba0ac48432b04c77a06f02e5ddf5bc79433`.
