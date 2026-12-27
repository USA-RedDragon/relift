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
