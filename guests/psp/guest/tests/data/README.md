# PSP test data

`hello.c`, `kernel.c`, `files.c`, `timeouts.c`, `alarms.c`, `callbacks.c` and `dispatch.c` are relift's own fixtures (MIT, like the
rest of relift). Each `.prx` is the build of its `.c`, a plain (unencrypted)
relocatable module; each `.expected` is what it prints. `kernel` covers threads
(priorities, start arguments, sleep and wakeup, delays, waiting for a thread's
end), semaphores, event flags, callbacks run by a CB wait, memory blocks of the
user partition and the system clock; `files` reads, seeks, lists and stats files
of a tree mounted as `ms0:`, `umd0:` and `disc0:` and writes one through
`host0:` (`tests/run.rs` builds the tree); `timeouts` pins when a wait with a
timeout ends: a thread waiting with a 1 microsecond timeout stays waiting
while the thread it let run reads the clock and deletes or signals its
semaphore, and a lone wait times out after max(timeout, 205) + 35
microseconds, or at once for 0 or 1; `alarms` pins alarms (a handler on no
thread that wakes the sleeping main thread about 41 microseconds past its
time, never sooner than 215 after the call; a handler that returns a time
going off again; cancel and refer) and the instruction clock: an alarm goes
off on time while the main thread spins in a loop without kernel calls;
`callbacks` pins callbacks: a CB wait runs them in creation order, a CB wait
inside a callback runs the ones notified meanwhile and the outer wait goes on,
sceKernelCheckCallback in a callback is an illegal context, sceKernelLockMutexCB
on a free mutex runs them, and a kernel address is no callback function;
`dispatch` pins that with dispatch suspended a better thread a signal readies
waits for the resume while one sceKernelStartThread starts runs at once, and
a better thread a terminate wakes runs only when the caller blocks.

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

`frame.c` draws an 8888 and a 565 picture into VRAM with plain stores and
shows each through a latched `sceDisplaySetFrameBuf`; `tests/run.rs` compares
the pictures the harness reads back (`RELIFT_PSP_FRAMES`) pixel for pixel.
`pad.c` prints the pad's samples at each vertical blank while `tests/run.rs`
holds buttons and the stick through `RELIFT_INPUT_SCRIPT`, then the ring
buffer and latch reads. Both link `-lpspdisplay -lpspctrl` before `-lpspuser`.
`vsync.c` prints the timing and state around the vertical blank (foreground
latch, waits inside the blank, sceDisplayWaitVblankStartMulti, the line
counters, the vertical sync, the blank's length, a controller peek's cost,
the idle cancel threshold, the RTC tick) and what a vertical blank
sub-interrupt handler sees; it links `vsync-imports.S` (the SDK's stub
library has no sceDisplayWaitVblankStartMulti, sceDisplayIsVsync,
sceDisplayGetVblankRest, sceDisplayAdjustAccumulatedHcount or, by name,
sceDisplayGetBrightness) after
`vsync.c`, and `-lpspdisplay -lpspctrl -lpsprtc` before `-lpspuser`.

`kernel.prx`, `files.prx`, `timeouts.prx`, `alarms.prx`, `callbacks.prx`, `dispatch.prx`, `frame.prx`, `pad.prx` and `vsync.prx` are built the same way with
`-fno-builtin -fno-tree-loop-distribute-patterns` added (so the compiler emits
no calls to the firmware's `strlen` or `memset`), with `kernel.c`, `files.c`,
`timeouts.c`, `alarms.c`, `callbacks.c`, `dispatch.c`, `frame.c`, `pad.c` or `vsync.c` for `hello.c`; `callbacks.prx` also
links `threadman-imports.S` (the SDK's stub libraries have no mutex calls)
after `callbacks.c`.

SHA-256:

- `hello.prx`: `5f8f20f1b60504429aa109f7a27bdba0ac48432b04c77a06f02e5ddf5bc79433`
- `kernel.prx`: `aeab7ec65d006ee03af2817b0eb690502a519f7fb9275def92deada0a105d6d5`
- `files.prx`: `d285ee0b11b10e906452e6d2eb1770a8fe96ae525b598030a2dbf12b6b1a499f`
- `timeouts.prx`: `2585397bc50c02356d016a9f330385c13a25a7c5e25441fe1b94f529b6e2aec0`
- `alarms.prx`: `0f17110d5d878cc74dd9d2387e59fc0bc1d050a3eb8d53f65df0841bfa0b6b45`
- `callbacks.prx`: `0e2d65633fd1176bad8e0162d551c3ebdb9266f56794d330ddb8646bb1db83f2`
- `dispatch.prx`: `5d985851f0f3e01e91025994e075a49abe7abba8810b6d476047a5bec1d8422a`
- `frame.prx`: `57d950968c20be5ef90e2cd5cbde24f84aba235d60689004ce7be581c0015d65`
- `pad.prx`: `76ea96616e1673682530eb9e988120f44a3d491095f513c0c539b59428f97dce`
- `vsync.prx`: `c40a341e410e2d51706da02f8c3283a5e1c6192c8d854dc8595443f35be250f4`
