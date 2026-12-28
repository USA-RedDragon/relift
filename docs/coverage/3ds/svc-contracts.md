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

## 0x09 ExitThread and recursive mutex ownership

`ExitThread` consumes no argument registers, does not return, and releases
mutexes owned by the exiting thread. This also releases a lock acquired
recursively: the recursion depth belongs to the old owner and is not
inherited by the next waiter.

For the mutex path, `0x13 CreateMutex` takes the initial-lock boolean in
`r1` and returns the result in `r0` and the mutex handle in `r1`. A
successful initially locked creation owns one level. `0x14 ReleaseMutex`
takes the mutex handle in `r0` and returns its result there. The owner
releases one level at a time. An invalid/wrong-type handle returns
`0xD8E007F7`; the runtime's existing non-owner result is `0xD8E0041F`.
`0x24 WaitSynchronization1` uses `r0` for the handle, `r2:r3` (low/high) for
the timeout, and `r0` for the result. A zero timeout still acquires an
available mutex; an unavailable mutex returns `0x09401BFE`. The regression
probes join a thread that acquired two levels before exiting, then acquire
its mutex with a zero timeout. A waiter also lends its effective priority
through the mutex to its owner, including through chains of waiting owners.
The loan ends when the wait ends or the owner fully releases the mutex;
recursive partial release does not end it. `GetThreadPriority` returns the
effective priority; `SetThreadPriority` changes the underlying priority.
The regression checks donation and withdrawal through those SVCs after a
higher-priority worker parks on a recursively held mutex.

Sources: [libctru `svc.s`](https://github.com/devkitPro/libctru/blob/b6a148795aa173d5708ddf8352bc6411c1671fad/libctru/source/svc.s)
for registers, [3dbrew, ExitThread](https://www.3dbrew.org/wiki/Multi-threading#ExitThread)
for release at exit, [3dbrew, Queueable mutex state](https://www.3dbrew.org/wiki/KMutex)
for per-thread ownership and mutex priority, and [Azahar mutex lifecycle](https://github.com/azahar-emu/azahar/blob/303e667317e0835d6725b4bbde7d26685005edc0/src/core/hle/kernel/mutex.cpp)
and [thread priority](https://github.com/azahar-emu/azahar/blob/303e667317e0835d6725b4bbde7d26685005edc0/src/core/hle/kernel/thread.cpp)
for behavior. Hardware result codes for exhaustion and inconsistent lock
state are not established by this test.

## 0x25 WaitSynchronizationN: validation and empty sets

`r1` is the guest address of the handle array, `r2` its count and `r3`
selects wait-all. The signed timeout is in `r0:r4` (low word first);
`r0` returns the result. Wait-any success returns a zero-based index
in `r1`. Validate every handle before consuming any signal, even when a
ready one-shot event comes before an invalid handle. An address arbiter,
shared-memory block or resource limit is not a waitable object; these
return `0xD8E007F7`. With a valid array address and zero handles, wait-all
succeeds immediately; wait-any with zero timeout returns `0x09401BFE`.
The empty-set test does not constrain the output index.

Sources: [libctru SVC wrappers](https://github.com/devkitPro/libctru/blob/b6a148795aa173d5708ddf8352bc6411c1671fad/libctru/source/svc.s)
for the ABI, [3dbrew SVC errors](https://www.3dbrew.org/wiki/SVC#Kernel_error-codes)
for result codes, and [Azahar's WaitSynchronizationN](https://github.com/azahar-emu/azahar/blob/303e667317e0835d6725b4bbde7d26685005edc0/src/core/hle/kernel/svc.cpp)
and object definitions for waitability and the empty wait-all case. The
emulator-reference cases are not claimed as hardware measurements.

## Native FIRM error-only entries

In the modeled 11.x ARM11 NATIVE_FIRM these entries do not carry out the
operation in their name. They consume no argument registers, return
`0xF8C007F4` in `r0`, and do not write an output buffer or terminate the
caller.

| IDs | Calls |
| --- | --- |
| `0x0E`, `0x10` | SetThreadAffinityMask, SetThreadIdealProcessor |
| `0x26` | SignalAndWait |
| `0x2E`–`0x31` | SendSyncRequest1–4 |
| `0x3B` | GetThreadContext |
| `0x4B`–`0x4E` | ReplyAndReceive1–4 |
| `0x74` | RandomStub |

The two thread setters were replaced by these error-only entries in
8.0.0-18. Earlier firmware's affinity mutation is not modeled. The
numbered IPC forms are distinct from the ordinary IPC calls `0x32` and
`0x4F`; their error result does not implement IPC.

Source: [3dbrew's SVC table and kernel result codes](https://www.3dbrew.org/wiki/SVC),
which list the above entries as stubs and document their result code.

## 0x33 OpenProcess, 0x34 OpenThread and 0x7D QueryProcessMemory

`OpenProcess` takes a process ID in `r1`; `OpenThread` takes the process
handle in `r1` and the thread ID in `r2`. Both return a result in `r0` and
on success a new independently closeable handle in `r1`. This guest has
one process. A missing process ID returns `0xD9001818`; a missing thread
ID in that process returns `0xD9001819`. A nonzero invalid or wrong-type
process handle returns `0xD8E007F7`. OpenThread with handle 0 or with a
known exited thread stops by name; these cases are not verified here.
The regression opens the application PID twice and closes one result;
the other handle still resolves to the same PID. This does not cover
lookup of system processes or the kernel's per-process handle-table limit.

`QueryProcessMemory` takes a process handle in `r2` and a virtual address
in `r3`. Its successful outputs in `r1` through `r5` are region base,
region size, permissions, memory state and page flags. It queries the same
address map as `QueryMemory` in the one-process model (`r0` gives the
result); a wrong or invalid process handle returns `0xD8E007F7`. Per-page
flags beyond the existing address model and other processes are not modeled.

Sources: [libctru `svc.s`](https://github.com/devkitPro/libctru/blob/b6a148795aa173d5708ddf8352bc6411c1671fad/libctru/source/svc.s)
and [3dbrew SVC](https://www.3dbrew.org/wiki/SVC) for ABI and query results;
[Azahar](https://github.com/azahar-emu/azahar/blob/303e667317e0835d6725b4bbde7d26685005edc0/src/core/hle/kernel/svc.cpp#L694-L725)
for the two missing-ID error values only. Those values have not been
independently verified against hardware.

## 0x65 GetProcessList

`r1` holds the output PID array, and `r2` holds its signed element
capacity. `r0` gives the result and `r1` the number of PIDs written.
Relift writes its one application PID only when capacity is positive.
With no capacity a mapped output address is still required, but no bytes
are written. For a positive capacity the entire PID must fit in writable
guest memory. The regression checks the count, PID, adjacent sentinel
and invalid output pointer. System and other application processes are
not enumerated. `GetThreadList` is still unimplemented: the public ABI
names its last parameter but does not establish all valid domains or
enumeration behavior.

Sources: [libctru wrapper](https://github.com/devkitPro/libctru/blob/b6a148795aa173d5708ddf8352bc6411c1671fad/libctru/source/svc.s),
[SVC signatures](https://www.3dbrew.org/wiki/SVC), and
[Azahar](https://github.com/azahar-emu/azahar/blob/303e667317e0835d6725b4bbde7d26685005edc0/src/core/hle/kernel/svc.cpp)
for the bounded loop and invalid-pointer result; the full writable-span
check is relift's VM safety rule, not a hardware result oracle.

## 0x2A GetSystemInfo: memory region selector

[3dbrew](https://www.3dbrew.org/wiki/SVC#GetSystemInfo) documents type
`0` parameters `0`–`3`. An undocumented parameter stops by name rather
than returning a successful zero as
[Azahar](https://github.com/azahar-emu/azahar/blob/303e667317e0835d6725b4bbde7d26685005edc0/src/core/hle/kernel/svc.cpp)
does. Relift still accounts only for the application region.

## 0x2B GetProcessInfo: handle counts and process properties

`r1` holds the process handle and `r2` the selector. `r0` gives the
result, with a successful signed 64-bit value in `r1` (low) and `r2`
(high). A missing or wrong-type handle returns `0xD8E007F7`.

| Selectors | Result for the current application process |
| --- | --- |
| `4`, `5` | Live handle-table slots and maximum simultaneously occupied slots. Closing the current-object aliases does not change either count. |
| `6`, `8` | Documented zero-valued kernel fields. |
| `7` | Guest threads that have not exited. |
| `9`–`18` | Error `0xD8E007ED`, not a successful output. |
| `19` | `0x100`, the memory-region flag for the emulated application process. |

This does not change the existing memory totals for `0`, `2` or the
linear offset for `20`. Unmodeled selectors keep their prior named stop
or error. System/base process flags and New 3DS QTM selectors remain
unmodeled.

Sources: [3dbrew, GetProcessInfo](https://www.3dbrew.org/wiki/SVC#GetProcessInfo),
[the kernel handle table](https://www.3dbrew.org/wiki/KProcess#KProcessHandleTable),
and [the exheader memory type](https://www.3dbrew.org/wiki/NCCH/Extended_Header).

## 0x17–0x19 Event reset modes

Guest `CreateEvent` supports an auto-cleared one-shot event and a sticky
event that stays signaled until `ClearEvent`. A request for pulse reset stops
before allocating an event: [3dbrew ResetType](https://3dbrew.org/wiki/SVC#enum_ResetType)
leaves pulse validity for events unresolved, whereas [Azahar Event](https://github.com/azahar-emu/azahar/blob/303e667317e0835d6725b4bbde7d26685005edc0/src/core/hle/kernel/event.cpp)
accepts pulse and wakes eligible waiters before clearing. This does not
change pulse timer behavior.

## 0x1A–0x1D Timer reset and wake behavior

`CreateTimer` takes the reset type in `r1`: one-shot (`0`), sticky (`1`),
or pulse (`2`). It returns the result in `r0` and the handle in `r1` on
success. `SetTimer` takes the handle in `r0`, the signed initial delay in
`r2:r3`, and the signed interval in `r1:r4` (low word first, nanoseconds).
`CancelTimer` and `ClearTimer` take the handle in `r0`: cancel disarms the
schedule, clear resets the pending signal. These three calls return the
result in `r0`: success is `0`, and an invalid or wrong-type handle is
`0xD8E007F7`. Negative time values are not supported.

A zero initial delay fires synchronously, so a poll immediately after
`SetTimer` can consume the expiry without waiting for the host timer thread.
A nonzero interval keeps subsequent expiries armed. Rearming replaces an
older deadline. Negative times stop by name: [3dbrew
KTimer](https://3dbrew.org/wiki/KTimer) says they are treated as null, while
[Azahar `SetTimer`](https://github.com/azahar-emu/azahar/blob/303e667317e0835d6725b4bbde7d26685005edc0/src/core/hle/kernel/svc.cpp)
returns out of range. The immediate expiry follows the normal path in
[Azahar `Timer::Set`](https://github.com/azahar-emu/azahar/blob/303e667317e0835d6725b4bbde7d26685005edc0/src/core/hle/kernel/timer.cpp).

At an expiry, a sticky timer allows all eligible waiters to consume the
signal until cleared. An acquired one-shot signal clears immediately. A
pulse also clears at acquisition, so one expiry cannot wake a second
waiter; the next scheduled expiry can. This patch does not change the
timer clock, pulse events, or the existing behavior when no thread is
waiting at the instant of a pulse.

Sources: [libctru `svc.s`](https://github.com/devkitPro/libctru/blob/b6a148795aa173d5708ddf8352bc6411c1671fad/libctru/source/svc.s)
for registers, [libctru `svc.h`](https://github.com/devkitPro/libctru/blob/b6a148795aa173d5708ddf8352bc6411c1671fad/libctru/include/3ds/svc.h)
and [3dbrew ResetType](https://www.3dbrew.org/wiki/SVC#enum_ResetType)
for one-waiter pulse timer semantics.

## 0x70 ControlProcessMemory: non-executable heap protection

The input registers are `r0` process handle, `r1` destination, `r2` source,
`r3` size, `r4` operation and `r5` permissions. The result is in `r0`.
Operation `6` changes permissions on an existing mapping and ignores the
source. This guest supports nonempty page-aligned regions of the current
process's committed private heap, selected by a real process handle. The
change to `R` (`1`) or `RW` (`3`) preserves bytes and does not change the
memory state. Success returns `0`; a missing or wrong-type real handle
returns `0xD8E007F7`. The current-process pseudo-handle, unsupported
ranges and executable permissions are named stops; this does not model
those kernel error results or permit writable code.

Sources: [libctru `svc.s`](https://github.com/devkitPro/libctru/blob/b6a148795aa173d5708ddf8352bc6411c1671fad/libctru/source/svc.s)
for registers, [3dbrew Memory Mapping](https://www.3dbrew.org/wiki/Memory_Management#Memory_Mapping)
for type 6, permission bits, and the pseudo-handle restriction, and
[3dbrew's result codes](https://www.3dbrew.org/wiki/SVC#Kernel_error-codes)
for the general invalid-handle result.

## 0x49 CreateSession, 0x32 SendSyncRequest, 0x4F ReplyAndReceive

[libctru's SVC wrappers](https://github.com/devkitPro/libctru/blob/b6a148795aa173d5708ddf8352bc6411c1671fad/libctru/source/svc.s)
show that `CreateSession` returns the server and client handles in `r1` and
`r2`, `SendSyncRequest` takes the client handle in `r0`, and `ReplyAndReceive`
takes the handle array, count and reply target in `r1`–`r3` and returns the
selected index in `r1`. Each returns its result in `r0`. [3dbrew IPC](https://www.3dbrew.org/wiki/IPC)
describes handle roles, TLS+0x80 command buffers, sending a reply before
receiving, the no-reply target zero and the `0xC920181A` disconnect result.
The general invalid-handle result is `0xD8E007F7`. On the supported path the
client blocks until the server replies or closes the corresponding endpoint.

Within the guest's single process, a server session queues synchronous
requests in arrival order and receives one at a time. The
[KServerSession layout](https://3dbrew.org/wiki/KServerSession) documents
first and last waiting request threads. Closing either endpoint releases
both the currently received request and any queued clients. The receive set
accepts up to `CTR_WAIT_MAX` server port and server session handles. It returns
the zero-based index of a ready handle in array order. A pending port can be
accepted separately; a disconnected session returns `0xC920181A` with
that session's index. A disconnected server port remains a named stop.
Other waitable object kinds are not supported by this call.
Reply-only with an empty receive set follows the behavior reported by
[Azahar](https://github.com/azahar-emu/azahar/blob/303e667317e0835d6725b4bbde7d26685005edc0/src/core/hle/kernel/svc.cpp)
and is not hardware-verified. IPC transfer supports normal words and type-0
IPC descriptors: aliases for shared handles, moves that close the original
only after creating the alias, and the sender process ID. A zero handle stays
zero. Type-1 static buffers in requests and replies are copied into the
receiver's indexed TLS buffer slot; the received command carries that slot's
address. A transfer exceeding the slot's capacity stops before copying.
Mapped and PXI buffers and an exiting server thread with an unreplied request
stop explicitly. The host-service IPC path is unchanged.

## 0x47 CreatePort, 0x48 CreateSessionToPort, 0x4A AcceptSession, 0x2D ConnectToPort

The [libctru SVC wrappers](https://github.com/devkitPro/libctru/blob/b6a148795aa173d5708ddf8352bc6411c1671fad/libctru/source/svc.s)
pass the name pointer and connection limit in `r2` and `r3` for `CreatePort`,
returning server and client port handles in `r1` and `r2`. The other three
calls take respectively a client port handle, server port handle, or name
pointer in `r1`, and return the session handle in `r1`. The result is in `r0`.
[3dbrew IPC](https://www.3dbrew.org/wiki/IPC#Ports) describes private ports
(null name), named ports, incoming connections and readiness for the server.
An incoming session becomes available to `AcceptSession` after connection;
waiting on the port does not consume it. The server takes the oldest queued
connection. A bad endpoint handle returns `0xD8E007F7`.

Relift models ports only in the guest process it runs. Names of one to eight
bytes and positive signed 16-bit connection limits are supported; unsupported
names and limits, including duplicates and collisions with `srv:`, stop.
The host `srv:` implementation is unchanged, and absent names remain named
stops. `0xD0401834` for a full port and `0xD8401823` with no pending session
are emulator evidence from [Azahar's error definitions](https://github.com/azahar-emu/azahar/blob/303e667317e0835d6725b4bbde7d26685005edc0/src/core/hle/kernel/errors.h),
not console measurements. Relift cancels unaccepted sessions on endpoint
close and does not close accepted sessions when the port itself closes;
precise close and capacity-release parity remains unverified.

## 0x70 ControlProcessMemory: private heap aliases

The same `r0`–`r5` calling convention applies to type `4` (map) and type
`5` (unmap). The [3dbrew memory mapping notes](https://www.3dbrew.org/wiki/Memory_Management#Memory_Mapping)
identify type `4` as mapping source `r2` to destination `r1`, and say an
already aliased source cannot be freed or mapped again and loses guest
permissions during the mapping. They identify both operations for
`ControlProcessMemory`. Relift supports an ordinary private RW heap source,
a free destination in the shared region, host-page-aligned ranges, and one
live guest thread when changing the mapping. The VM maps both views of one
shared object; guest access is R or RW only at the destination. Exact-match
unmap with permission zero restores a private RW source containing the same
bytes, and removes the destination. Unsupported cases stop rather than
reporting successful mappings or guessed errors. The tags, host alignment,
window restrictions and single-thread requirement describe this model;
console coverage is tracked in `NEEDS-HARDWARE.md`.

`0x71 MapProcessMemory` and `0x72 UnmapProcessMemory` remain named stops.
[libctru `svc.s`](https://github.com/devkitPro/libctru/blob/b6a148795aa173d5708ddf8352bc6411c1671fad/libctru/source/svc.s)
passes their three arguments through unchanged: process, destination, and
limit. [3dbrew](https://www.3dbrew.org/wiki/Memory_Management#Memory_Mapping)
describes a fixed code/heap overlay, with the source code mapped RW at the
destination even when its original view is executable. Relift has no
separate loader process to receive that mapping and must not expose a
writable alias of lifted executable code. A heap-only result returned for
the full overlay would be false success.

## Guest mapped IPC (`0x32`, `0x4F`)

[3dbrew, Buffer Mapping Translation](https://www.3dbrew.org/wiki/IPC#Buffer_Mapping_Translation)
documents descriptors `0xA`, `0xC` and `0xE`, the writable non-executable
receiver mapping, preservation of the low address bits and source permissions,
and copy-back for `0xC` and `0xE`. The pinned
[Azahar IPC reference](https://github.com/azahar-emu/azahar/blob/303e667317e0835d6725b4bbde7d26685005edc0/src/core/hle/kernel/ipc.cpp)
also leaves the server's translated pointer in the reply command buffer.

Relift supports single-page fragments from loaded private data and ranges
within one stable backing, on hosts with 4 KiB pages. Each active request keeps
its own mapping; another session can receive a separate mapping before the
first replies, and clients queued behind an active request do not get a
mapping until their request is received. The receiver aliases whole pages
at the source offset and gets private copies of the partial head and tail.
Writes to whole pages are visible to both views before reply; a matching
output-mode reply copies only the in-range bytes of the partial pages back to
the original writable range and drops the mapping. For a backed range the
partial-page writeback requires the same source backing and byte offset.
A fragment without a backing object is admitted only if it's loaded private
data entirely below the IPC window: the guest cannot free or replace pages
there. A private heap fragment without a stable backing stops before a
receiver mapping is published. The mapping is
non-executable and has an unmapped page on each side. A mapped shared block
keeps its backing independently of whether it still has a handle. The loader
also provisions stable backing for non-overlapping, aligned RW image segments
below the IPC window, before any guest thread starts. These pages retain their
private tag and original permissions; full-page IPC aliases map only the
receiver view. The initial stack allocation and new normal RW ControlMemory
commits also acquire backing before guest access. Thread creation uses the
caller's stack pointer without remapping it. Freeing or explicitly rebinding
part of a private allocation retires only the affected pages from IPC lookup;
an already mapped receiver continues to own its original backing. Heap alias
creation retires the source pages as soon as their host view changes. If source
retagging then fails, the original permissions are restored to the new view
without republishing the retired pages, and the destination is discarded.
Linear, executable, unbacked whole pages, ranges across distinct backings,
two fragments without an intervening whole page, unreturned or nonmatching
replies, and PXI remain named stops. In
particular, a reply omitting a mapping descriptor does not claim success with
an unmap: the documented retention behavior is not implemented. Guest TLS
and payload ranges are checked before host copies; a failed checked transfer
stops rather than reporting success. Public sources do not give a result
code for the rejected mapped-buffer cases. Last-handle disconnect retains
an unreleased mapping and its backing instead of reporting successful close.
Guard pages are inaccessible; their QueryMemory state is not confirmed on
hardware.
