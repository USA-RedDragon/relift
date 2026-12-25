# runtime/guests/xbox

The original Xbox under the IA-32 layer (`runtime/cpus/x86`), with no BIOS,
no MCPX ROM and no kernel code: the xboxkrnl exports a title imports by
ordinal are served by host code.

## Memory map

| Guest range | What |
| --- | --- |
| `0x00000000`-`0x03FFFFFF` | 64 MiB RAM, the title's view; titles load at `0x00010000` |
| `0x80000000`-`0x83FFFFFF` | the same RAM (one shared mapping), the kernel's view; physical = address & `0x03FFFFFF` |
| `0x8F000000`-`0x8F00FFFF` | kernel stubs: ordinal n at `0x8F000000 + 16 n` |
| `0x8F010000`-`0x8F011FFF` | kernel data page: the exported variables (KeTickCount, XboxKrnlVersion, HalDiskSerialNumber, ...) |
| `0xFD000000` | NV2A (16 MiB), reserved with no access for the GPU layer |
| `0xFE800000` | APU (512 KiB), reserved |
| `0xFEC00000` | ACI (AC'97), reserved |
| `0xFED00000`, `0xFED08000` | OHCI USB 0 and 1, reserved |
| `0xFEF00000` | NVNet, reserved |
| `0xFF000000` | flash (16 MiB, to the top), reserved |

Physical pages are handed out by one page allocator (`xb_pages_alloc`):
contiguous, system and pool memory come back in the `0x80000000` view, Nt
virtual memory in the title view, identity mapped onto the physical page.
Pages below `0x10000` stay with the kernel, so no allocation is ever at 0.

## Exports

`table.c` holds every ordinal 1-378 with its convention and argument bytes
(nxdk `xboxkrnl.exe.def`): stdcall exports pop their arguments, fastcall
exports take the first two in ECX and EDX and pop the rest, DbgPrint is cdecl.
`rl_xbox_bind_thunks` rewrites a title's thunk table; `rl_xbox_kernel_unit`
is the unit of the stubs. A stub calls `rl_xbox_kcall`, which stops the
program with a report naming the ordinal and its name when there is no
implementation.

The SMBus model (SMC, ADM1032, EEPROM, video encoder) is described in
`hal.c`.

## Threads and the dispatcher (`ps.c`)

- One core: every guest thread is a guest context on a host fiber of the host
  thread that runs the machine (`core/fiber.h`, as the PSP layer does), so the
  run token is simply the fiber that runs and a run is deterministic. The
  highest priority ready thread runs (0-31, FIFO within a priority); a thread
  readied above the running one preempts it at the end of that kernel call.
  The token changes hands only at kernel calls; quantum preemption of lifted
  code that never calls the kernel is not done yet.
- The calling host thread becomes the first guest thread on first use.
  KTHREAD/ETHREAD records are pages of system memory in the kernel view
  (Header type 6, StackBase/Limit, TlsData, Priority, UniqueThread).
  KeGetCurrentThread returns it; the KPCR at `fs:0` is not modelled yet.
- Dispatcher objects stay in guest memory as the XDK lays them out; the wait
  bookkeeping is host side, keyed by object address (the guest wait lists
  stay empty). Waits: any/all, timeouts (100 ns, negative = relative),
  STATUS_TIMEOUT, STATUS_WAIT_0 + n, STATUS_ABANDONED + n. Alertable waits
  and APCs are not implemented.
- Time is virtual: KeInterruptTime advances 1 us per kernel call and by
  KeStallExecutionProcessor's interval, and jumps to the next due timer or
  wait when every thread waits; KeTickCount, the system time and the
  performance counter follow it. A wait nothing can end stops with a
  deadlock report.
- Timers (one-shot and periodic) fire at the end of a kernel call below
  DISPATCH_LEVEL and while idle; their DPCs and KeInsertQueueDpc's run at
  DISPATCH_LEVEL on a DPC context of their own.
- PsCreateSystemThread(Ex): kernel stack and TLS from system pages, started
  through SystemRoutine(StartRoutine, StartContext) when given, else
  StartRoutine(StartContext); its return or PsTerminateSystemThread ends it
  and signals the thread object.
- Nt objects (event, semaphore, mutant, timer) are 0x40-byte pool cells with
  an OBJECT_HEADER in front, behind a host handle table (handles are
  multiples of 4, NtCurrentThread is -2); ObReferenceObjectByHandle checks
  the object type export, ObfDereferenceObject frees the cell with the last
  reference.
- Critical sections wait on their embedded synchronization event.

## Later: files

Nt*/Io* on host folders for D: (the title's tree), T:, U:, Z: (per-title
save and cache folders), the object namespace (`\??\D:`, `\Device\CdRom0`,
`\Device\Harddisk0\Partition1`); every one stops with its name until then.