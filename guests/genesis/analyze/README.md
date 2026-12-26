# relift-genesis-analyze

Static code discovery for the Mega Drive.

## Coverage against the oracle

The analyzer runs without a trace. We compare its results with preserved
traces of two MIT-licensed homebrew release builds. The oracle ran for
3000 frames, with random input starting at frame 1000 (seed 1, six frames
per input). The ROMs are not included.

An executed start is a distinct 68000 instruction address in the trace.
False code counts discovered starts inside another executed instruction
or inside the ROM source of a traced DMA transfer. The number in parentheses
counts unresolved sites that the trace executed.

| ROM | 68k found | 68k executed found | missed | false code | unresolved sites (executed) | Z80 image vs oracle dump | Z80 executed found |
|---|---:|---:|---:|---:|---:|---|---:|
| 128 KiB | 16367 | 6856 of 6856 | 0 | 0 | 222 (79) | 8192 of 8192 | 8 of 8 |
| 256 KiB | not re-measured | - | - | - | - | - | - |

The smaller build covered every traced instruction start, but 79 executed
sites still have uncertain destinations. Discovery keeps known targets as
seeds even when it cannot prove that they cover every possible transfer.
The larger build exceeded the measurement time limit, so no current counts
are available for it.

Callees' writes through their pointer arguments are summarized per function and applied in each caller: into the caller's stack (out-parameters and arrays of locals), RAM, or on up through the caller's own pointer arguments. Object pointers in such arrays reach the calls through their fields, including fields of strided RAM records and fields copied by longs at another alignment.

States are kept apart per stack depth at each block (up to four depths), so a path whose stack is known is never joined with one whose stack is not; writes through a pointer argument at more than eight distinct offsets count as a fill at an unknown index, which may change the caller's locals but never its return address or saved registers.
