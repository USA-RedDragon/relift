# Nintendo 3DS Y2R coverage gaps

Sources: [3dbrew IPC and enum definitions](https://3dbrew.org/wiki/Camera_Services#y2r:u), [Old 3DS registers](https://3dbrew.org/wiki/Y2R_Registers), [Corelink DMA](https://3dbrew.org/wiki/Corelink_DMA_Engines), and pinned Azahar [service](https://github.com/azahar-emu/azahar/blob/303e667317e0835d6725b4bbde7d26685005edc0/src/core/hle/service/cam/y2r_u.cpp) and [converter](https://github.com/azahar-emu/azahar/blob/303e667317e0835d6725b4bbde7d26685005edc0/src/core/hw/y2r.cpp). The Azahar converter explicitly distinguishes tile layout on complete eight-row strips from garbage or missing interrupts on malformed tails; its linear 90°/270° odd final-strip output is a model, not the hardware result. It uses an estimated completion delay, not a hardware timing measurement.

| Command rows | Remaining evidence for complete status |
|---|---|
| `0001`, `0003`, `0005`, `0007` | Console behavior for out-of-domain values, upper bits, and writes while conversion is active; formally establish legal geometry for the selected modes. |
| `0002`, `0004`, `0006`, `0008` | Reset, pre-initialize and post-finalize values; raw register round trips are proven once written. |
| `0009/000A`, `000B/000C` | Spatial and temporal dither effect and enable/reset readback; Azahar stores flags but does not dither. |
| `000D/000E`, `000F` | IRQ enable gating, event identity/reset mode and signal ordering against destination visibility and busy state. Azahar stores the flag but does not gate signaling on it. |
| `0010/0011/0012/0013`, `0018` | Unit tails, signed/negative stride behavior, hardware DMA permissions and non-current process cases. Positive own-process whole units do not establish those edges. |
| `0014/0015/0016/0017`, `0019` | Per-plane completion sequence, status before first DMA, and status across stop/restart; no timing oracle. |
| `001A/001B` | Console invalid-value/upper-bit reply and reset readback; documented transport and positive widths through 1024 are exercised. |
| `001C/001D` | Actual hardware behavior for height 1024 (Azahar retains the previous height), reset readback, and invalid-value/upper-bit reply. |
| `001E` | Raw coefficient word write is already complete; interpreting those words during conversion is separate. |
| `001F`, `0020`, `0021` | Initial coefficient bank and selector width/invalid cases; canonical presets are exercised. |
| `0022/0023` | The IPC word is s16, but Azahar uses only a byte for packing; verify readback, reset and effects for upper bits and sign. |
| `0024/0025` | Verify default/reset and each raw weight lane, then determine how weights affect quantization in both dither modes. |
| `0026` | Fractional rounding, coefficient sign, malformed tails, dithering, and timing; exact integer model is checked across all documented enum values for full strips and on supported linear tails, including 2- and 6-row tails at 90 and 270 degrees. The cited Azahar hardware notes explicitly flag non-mod8 tiled output and odd-height linear quarter-turn alignment/completion as divergent. Odd-height 4:2:0 requires a final chroma-row rule not established by the packet or fixed-point RGB equation. |
| `0027/0028` | Cancellation guarantees, busy visibility window and event/transfer-status transitions. No fixed busy duration is sourced. |
| `0029/002D` | The canonical Set request updates supported format, geometry, byte alpha and the preset from three words in a seven-word request. Capture words 4–7 independently nonzero, invalid fields amid valid fields and the register state after rejection. For Get, prime words 2–8 and record exact reply extent, selector, padding and alpha after a preset write and then a custom coefficient write. 3dbrew describes three output words; Azahar serializes a larger internal configuration. |
| `002A` | Connected-count semantics and edge cases; Azahar returns a stub zero. |
| `002B/002C` | Initialization/finalization ownership and ordering, repeat behavior, retained fields, and pending work cancellation. |
| `*` | No full service claim while the above gaps remain. |

For a channel let `S` be the coefficient-weighted sample sum and `N = floor(S/8) + channel_offset`. Let `r = N - 32*floor(N/32)` (0–31 even for negative N). Azahar evaluates `clamp(floor((N+24)/32))`; compared with no additive bias it raises the unclamped level exactly for `r >= 8`, and compared with a +16 half-up bias it raises it for `8 <= r < 16`. Neither comparison changes a valid pixel if both values saturate to the same end. Even where an 8-bit channel differs, RGB555/RGB565 packing hides a difference unless it crosses the channel's quantization boundary (multiples of 8 for 5 bits and 4 for 6 bits). For example `S = 320`, offset 0 gives `N = 40`, `r = 8`: Azahar yields 2 while both alternatives yield 1; for `N = 248` the candidates yield 8 versus 7, and the disagreement survives 5-bit packing. Exact-integer fixtures make `r = 0`; they cannot settle those fractional cases.
