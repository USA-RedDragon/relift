# Nintendo 3DS kernel cases needing console verification

Use authored homebrew only. Record the hardware model and firmware, exact
input registers, result code and output registers on each attempt. A relift
or emulator run is not console evidence.

| Calls | What to check |
| --- | --- |
| `0x49`, `0x32`, `0x4F` | Reply-only with count zero, including the returned index, and the result/index when either endpoint is closed during a request. |
| `0x32`, `0x4F` | Ordering of multiple clients on a single session; ownership and cleanup when a server exits before replying. |
| `0x47`, `0x48`, `0x4A`, `0x2D` | Exact name and limit validation, full-port and empty-accept results, pending session cancellation on endpoint close, and duplicate named ports. |
| `0x0D`, `0x0F` | Exact initial affinity masks and reported ideal core for special creation values `-2` and `-1`. |
| `0x1A`, `0x1B` | Pulse timer wake order and timing with two parked waiters; contrast with pulse events. |
| `0x70` | Own-process type 4/5 states and result/precedence matrix: source permission and original-RW restoration, partial unmap, destination bounds, aliases in multithreaded homebrew, and attempts to free the mapped source. |
| `0x71`, `0x72` | Whether a process can map its own code/heap overlay under an ordinary homebrew access mask, and whether any data-only overlay is legal without a writable code alias. |
| `0x70` | Private heap protection and error/precedence matrix for unaligned, empty, partially mapped and alias-handle inputs. |

## Debug and privileged SVC audit

No additional handlers qualified. [3dbrew's kernel capability description](https://www.3dbrew.org/wiki/Multi-threading#CreateProcess)
puts application access normally at `0x3D` or below, and not every call
in that range is enabled. Presence in a firmware/SVC table or libctru is
not evidence that ordinary homebrew's process has the corresponding bit.
This audit does not alter the existing `Break`, `OutputDebugString`, or
firmware-specific stub behavior.

| Calls left as named stops | Missing evidence |
| --- | --- |
| `0x3E` ControlPerformanceCounter | [libctru's header](https://github.com/devkitPro/libctru/blob/b6a148795aa173d5708ddf8352bc6411c1671fad/libctru/include/3ds/svc.h) lists operations and register/event selectors; it does not establish ordinary access, complete result codes or ownership and per-core counter behavior. |
| `0x60`–`0x64`, `0x67`–`0x6D` debugger calls | [3dbrew SVC](https://www.3dbrew.org/wiki/SVC#Debugging) describes debug events and kernel prerequisites; relift has no authorized debug-domain model. Confirm access and exact lifecycle only where enabled by the normal loader. |
| `0x65`, `0x66` GetProcessList/GetThreadList | [libctru](https://github.com/devkitPro/libctru/blob/b6a148795aa173d5708ddf8352bc6411c1671fad/libctru/include/3ds/svc.h) gives the arguments, not ordinary access or full behavior for zero/negative counts, truncation, ordering, and handle/access errors. |
| `0x50`, `0x51`, `0x55`–`0x5A`, `0x73`, `0x75`–`0x7C` | [3dbrew's SVC table](https://www.3dbrew.org/wiki/SVC#System_calls) lists interrupts, DMA, process and system controls, but does not establish an ordinary-homebrew contract. No host hardware, foreign process or system-wide effects are simulated. |
