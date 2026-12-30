# NVN completion gaps

The console's behavior when `nvnQueueFinish` is behind an event that is never signaled is unknown. In relift, the calling thread waits without holding the renderer lock. If the renderer makes no progress for five seconds, that call logs one `nvnQueueFinish: queue … replay stalled behind an event or sync; still waiting` warning and keeps waiting. It does not declare the queue complete on a timeout. Guest process exit can interrupt the wait.

A failed `vkEndCommandBuffer` discards that batch’s counter reports. The wait regression injects a timeout only after a real fence completes; it does not establish recovery from an uncompleted fence or device loss. A poisoned speculative check still blocks the open batch.

Conditional predicates have 64 entries per recording batch. A full batch can still require a flush and a CPU comparison. The slot-reuse checks exercise the allocator and cache lifetime without a device; they do not establish recovery from a failed fence wait.

The checks-only indirect draw observer snapshots one callback per record. Unregistering it does not wait for callbacks already selected by the owner; drain replay before retiring observer state.

Concurrent ordinary guest memory accesses rely on the behavior of the supported compilers, not an ISO C guarantee. CPU replay samples each indirect draw word once. Racing guest stores can still tear a word or mix old and new fields.

## Console probe (not run)

Use an authored NVN program with two guest threads. Submit a command list containing an event wait followed by a fence to queue A, then emit a marker immediately before calling `nvnQueueFinish(A)` and another after it returns. Start with the event unset. Have the other thread emit a heartbeat and run a fence on an independent queue. In the control run, signal the event after a delay and record whether A's fence and the second marker follow. In the never-signaled run, record the same markers for a bounded observation window, then request normal title exit while leaving the event unset. Capture whether exit succeeds and any error or diagnostic reported by the console. A missing second marker within the window shows only that Finish did not return within that window, not that the console waits indefinitely.
