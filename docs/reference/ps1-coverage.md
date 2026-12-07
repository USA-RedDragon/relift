# PS1 coverage against psx-spx

What the PlayStation guest (`guests/ps1`, `runtime/guests/ps1`, `cpus/mips/src/r3000a`) answers, by psx-spx section. Status: **done** (modeled, with a test or a capture), **partial** (what is missing is named), **missing** (no code). "Capture" means a ps1-tests console log or image; "oracle" means Mednafen run as a separate process (`check/oracle/mednafen`, never linked). Every `inferred:` behavior is labeled in the source and listed in GAPS.md. Counts at the end are computed from these tables by `check/ps1-tests/coverage.sh`.

The ps1-tests results are in [ps1-tests.md](ps1-tests.md).

## CPU and GTE

| Item | Status | Notes |
|---|---|---|
| MIPS I integer set, load delay, branch delay | done | lifted from `gen/r3000a.sail`; load-delay twins |
| Multiply and divide (HI/LO, timing) | partial | results exact; no cycle model for the unit's latency |
| COP0 registers, Status/Cause, RFE, interrupts | done | `runtime/cpus/r3000a` |
| Exceptions: interrupt, address error, syscall, break, overflow, COP unusable | done | alignment traps and BadVAddr tested |
| Exception: reserved instruction (undefined opcode) | missing | an undefined word stops the guest (`rl_undefined`); psx-spx and ps1-tests cpu/cop expect exception 10 |
| Instruction cache, scratchpad, cache isolation (Status.IsC) | partial | scratchpad done; no instruction cache, so code in I/O and cache tricks differ |
| Memory access time per region | partial | measured values from cpu/access-time, `inferred:` |
| GTE: all 64 commands, registers, flags | done | 1150 ps1-tests answers pass (lifter test) |
| GTE command timing | partial | fixed cycles per command, see GAPS.md |
| COP1, COP3 | n/a | absent on the console; use raises COP unusable |

## GPU

| Item | Status | Notes |
|---|---|---|
| GP0 02 fill | done | |
| GP0 20-3F polygons (flat/gouraud, textured, semi, quad) | done | rasterizer fitted to ps1-tests images |
| GP0 40-5F lines and polylines | partial | lines image differs by 362 pixels |
| GP0 60-7F rectangles, sprites | done | |
| GP0 80 VRAM to VRAM | partial | overlapping copies differ |
| GP0 A0 CPU to VRAM, C0 VRAM to CPU | done | |
| GP0 E1-E6 environment | done | draw-to-display bit not modeled |
| GP0 01 cache clear, 1F IRQ, 03 | done | |
| GPU command FIFO (16 words), texture cache, CLUT cache | missing | commands take effect on arrival |
| GP1 00-10 | done | GP1 10 answers GPU type 2 |
| GPUSTAT, busy bits, DMA direction | partial | interlace field bit and VRAM-read busy bits missing |
| Display ranges, video modes, 480i | partial | no borders; present path in `present.c` |
| Draw timing | partial | per pixel from the bandwidth log, `inferred:` |

## SPU

| Item | Status | Notes |
|---|---|---|
| 24 voices, ADPCM, ADSR, pitch, gaussian | done | sample-exact against the oracle |
| Reverb, noise, capture buffers | done | oracle |
| CD audio, XA mixing | done | XA drift 24 ppm, GAPS.md |
| SPU RAM transfer, DMA, IRQ address | partial | transfer rate unverified; DMA sync mode 0 fails memory-transfer |
| External audio input | missing | |
| Host audio output | partial | stream produced, not played |

## CD-ROM

| Item | Status | Notes |
|---|---|---|
| Commands 01-03, 06-16, 19, 1A, 1B, 1C, 1E | done | |
| 04 Forward, 05 Backward (CDDA) | missing | |
| 17 SetClock, 18 GetClock, 1D GetQ | missing | |
| 1F VideoCD, 50-57 secret/unlock | missing | |
| Response timing | partial | averages used; boot and CD 23 frames, GAPS.md |
| XA 4-bit ADPCM, filter, file/channel select | done | |
| XA 8-bit ADPCM, emphasis | missing | plays silence |
| Shell open, disc swap | partial | status bits differ in cdrom/disc-swap |
| Sector buffer beyond oldest/newest, Setmode bit 4 | missing | |

## MDEC

| Item | Status | Notes |
|---|---|---|
| Commands 1, 2, 3, status, control, DMA 0/1 | done | captures match |
| 4/8/15/24-bit output | done | |
| Decode timing | missing | finishes at once |
| DMA block-size handling on read | partial | mdec/4bit and 8bit differ |

## DMA

| Item | Status | Notes |
|---|---|---|
| Channels 0-6, DPCR, DICR | done | dma/dpcr passes |
| Sync modes 0, 1, 2 (linked list) | done | |
| Chopping, priorities | partial | `inferred:` fit to chopping log |
| OTC (channel 6) | done | |
| Timing of CD-ROM channel | partial | `inferred:` |

## Timers

| Item | Status | Notes |
|---|---|---|
| Root counters 0-2, clock sources, sync modes | done | |
| Counter latency of register reads | partial | timers log differs by two cycles |
| IRQ modes (once/repeat, pulse/toggle) | done | |

## SIO and peripherals

| Item | Status | Notes |
|---|---|---|
| SIO0 pad, digital | done | oracle |
| Analog/DualShock configuration commands | missing | |
| Memory card read/write/ID | done | late /ACK, Get ID differ |
| Multitap | missing | |
| SIO1 serial | missing | |
| Expansion region 1/2/3 reads | partial | EXP3 read faults; open bus not modeled |

## BIOS functions (A0/B0/C0, HLE)

Totals use the 170 A, 94 B and 30 C entries psx-spx names. "done" includes functions with the BIOS's listed bugs.

| Group | Functions | Status |
|---|---|---|
| Events (B 07-0D, 20) | DeliverEvent, OpenEvent, CloseEvent, WaitEvent, TestEvent, Enable/DisableEvent, UnDeliverEvent | done |
| Exceptions (B 17-19, C 02/03/0A/0D, SYS 01/02) | ReturnFromException, Set*Exit, SysEnq/DeqIntRP, ChangeClearRCnt, SetIrqAutoAck, critical sections | done |
| Timers (B 02-06) | init_timer, get_timer, enable/disable_timer_irq, restart_timer | done |
| TTY (A 3B-3F, B 3C-3F) | Printf, puts, putchar, getchar | done (gets missing) |
| Strings (A 15-24) | strcat to strstr, with bugs | done |
| Memory (A 27-2E) | memcpy family, bzero, bcmp | done |
| Numbers (A 0A-12, 25, 26) | todigit, strtol, atoi, atob, toupper, tolower, abs | done |
| rand, srand, setjmp, longjmp (A 2F, 30, 13, 14) | | done |
| Heap (A 33-39) | malloc, free, calloc, realloc, InitHeap | done |
| GPU (A 49) | GPU_cw | done; A 46-4E others missing |
| Pad (B 12, 13, 5B) | stubs: the pad driver is the runtime's | partial |
| Card (B 4A-50, 5C, 5D, A 55, 70, AB-AF) | slots answer "no card" | partial |
| Files (A 00-09, B 32-3B, 40-47, 54-59) | open, read, write (tty only), close, firstfile | partial: write to fd 1/2 only |
| CD-ROM (A 54, 71, 72, 78, 7C, 7E, 81, 90-95, 9E, A2-A6) | CdRemove only | missing |
| Threads (B 0E-10, C 05, SYS 03) | OpenTh, CloseTh, ChangeTh | missing |
| Kernel memory (B 00, 01, A 9F) | alloc_kernel_memory, SetMem | missing |
| Misc (A 31, 35, 36, B4, C 04, C 13, C 1A, C 1B, C 1D) | qsort, lsearch, bsearch, GetSystemInfo, ... | missing |
| Boot-internal (A 45, C 07-09, 12, 1C) | not called by programs | n/a |
| PC file server (BRK 101-107) | | n/a |

Anything not in the table stops the guest with its name and number (`rl_guest_fatal`), so a program finds the next missing function by running.
