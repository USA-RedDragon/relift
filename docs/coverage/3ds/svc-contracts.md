# ARM11 kernel call contracts

## 0x2C GetThreadInfo

`r1` is a thread handle and `r2` is the selector. `r0` is the result;
libctru's wrapper copies `r1:r2` to its result buffer, but the kernel does
not return a successful value for any selector. Validate the handle first:
zero, closed, or non-thread handles return `0xD8E007F7` (bad handle).
A valid thread handle, including the current-thread alias `0xFFFF8000`,
returns `0xD8E007ED` (bad enum) for every selector. No output value is
specified on error. These errors return to the caller; they do not stop it.

Sources: [libctru `svc.s`](https://github.com/devkitPro/libctru/blob/master/libctru/source/svc.s)
for the wrapper registers; [3dbrew, GetThreadInfo](https://www.3dbrew.org/wiki/Multi-threading#GetThreadInfo)
for the return codes and [3dbrew, Threads](https://www.3dbrew.org/wiki/Multi-threading#Threads)
for the current-thread alias.

## 0x0D GetThreadAffinityMask and 0x0F GetThreadIdealProcessor

For `0x0D`, `r0` is the guest output pointer, `r1` the thread handle,
and `r2` the processor count. The supported case is the two-entry Old 3DS
array: one enable byte for each processor in processor-number order. With
this guest's default AppCore process, creation mode `-2` inherits its
core-0 mask. Mode `-1` enables both cores. An explicit processor enables
that core and core 0. A wrong or missing thread handle returns `0xD8E007F7`
and does not write the array. Other counts and invalid output ranges are
named stops until their exact error behavior is known.

For `0x0F`, `r1` supplies the thread handle. On success `r1` returns the
signed ideal processor from thread creation, not the processor currently
holding the thread. Both calls return their result in `r0` (`0` on success).
`0x0F` returns `0xD8E007F7` for an invalid or wrong-type handle. Core
placement stays fixed in the present scheduler; this slice does not
implement mutating affinity, dynamic migration or New 3DS scheduling.

Sources: [3dbrew, Kernel ABI](https://www.3dbrew.org/wiki/Kernel_ABI) for
registers, [KThread](https://www.3dbrew.org/wiki/KThread) for creation
settings, and [libctru `svc.h`](https://github.com/devkitPro/libctru/blob/b6a148795aa173d5708ddf8352bc6411c1671fad/libctru/include/3ds/svc.h)
for the affinity buffer type and processor count. The legacy two-byte
buffer interpretation and special ideal-processor values are not yet
checked against physical hardware.
