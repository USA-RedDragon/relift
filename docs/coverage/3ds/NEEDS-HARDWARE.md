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
