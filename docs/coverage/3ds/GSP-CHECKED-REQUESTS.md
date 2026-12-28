# Nintendo 3DS GSP request validation

[3dbrew FlushDataCache](https://3dbrew.org/wiki/GSPGPU:FlushDataCache) documents the linear-memory restriction and result `0xE0E02BF5`; [InvalidateDataCache](https://3dbrew.org/wiki/GSPGPU:InvalidateDataCache) also admits VRAM. [Azahar GSP](https://github.com/azahar-emu/azahar/blob/303e667317e0835d6725b4bbde7d26685005edc0/src/core/hle/service/gsp/gsp_gpu.cpp) corroborates those cases and uses no stale CPU-cache model. This runtime has coherent guest memory for these requests, but the checks remain observable. The subset does not assume behavior for unmapped, zero-byte, crossing-VRAM, or non-current-process requests.

The [GSP service table](https://3dbrew.org/wiki/GSP_Services) requires relay flag bit zero for both VRAM commands and GPU rights for ResetGpuCore. Azahar corroborates the denials and their `0xD8202A06` result. [RestoreVramSysArea](https://3dbrew.org/wiki/GSPGPU:RestoreVramSysArea) describes a no-saved-state no-op; it does not establish timing for that path. See [VRAM snapshots](GSP-VRAM-EVIDENCE.md) for the supported foreground model and its limits. An authorized GPU reset still stops by name. [SetInternalPriorities](https://3dbrew.org/wiki/GSPGPU:SetInternalPriorities) requires both priorities to be below `0x40`; Azahar supplies `0xE0E02BE8` for that rejection. See [application callers and compatibility limits](GSP-APPLICATION-CALLERS.md) for accepted priorities, remaining argument gaps, and public caller evidence.

QoS, performance recording, and the 3D LED rows are unchanged; the earlier coverage correction remains in force.

## Retired direct requests

The [GSP service table](https://3dbrew.org/wiki/GSP_Services) lists SetCommandList (`0x00060082`) and RequestDma (`0x000700C2`) as retired stubs that do not require GPU rights. [Azahar's handlers](https://github.com/azahar-emu/azahar/blob/303e667317e0835d6725b4bbde7d26685005edc0/src/core/hle/service/gsp/gsp_gpu.cpp) corroborate the one-word success reply without starting any work. The old descriptor payloads are not publicly documented. Relift accepts the published headers through normal IPC descriptor validation; it does not interpret the retired payloads or run the old operations.

The running fixture requires `0x00060040, 0` and `0x00070040, 0`, unchanged guarded memory and shared command and interrupt queues, no command-list hook call, and no relay signal. It then submits the pending work using TriggerCmdReqQueue to prove that the same queues, hook, relay and DMA destination actually observe work.
