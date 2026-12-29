# Offline measurement bodies

`python3 -B build.py ../../sdk OUTPUT NAME` produces an unsigned ET_DYN body in a fresh directory. The build checks the exported entry and the exact dynamic imports. It does not contact, install on, or run on a console. The host tests are synthetic file and driver checks, not hardware measurements.

The only files created by the entry are below its trusted caller-supplied directory. All are exclusive, mode 0600. Open failure is a stop, not a reason to overwrite a previous run.

* `zero-smoke`: only `zero-smoke.txt` containing `relift zero smoke 1` and LF. Check with `check_smoke.py`.
* `zero-control`: only `zero-control.txt` containing `pending`, `12345678`, `ok`, each with LF. Check with `check_control.py`.
* `zero-groups`: `zero-status.txt` and `zero-results.txt`. Require 12 `pending` / `saved` line pairs, final `ok`, entry return zero, and `python3 -B check-results.py zero-results.txt` exit zero. Compare signs to `probe-decisions.tsv`. A complete result is 96 records and one footer, 7794 bytes total. A nonzero control result or failed completion stops collection; an unexpected arithmetic answer remains in the capture for the checker to reject.

Before submission the collector fills twelve 1 KiB slots with distinct programs and S_ENDPGM padding. No shader is modified after submission. A group writes eight raw results, a first-line marker (47525000 + group) and a final-line control (12345678 + group) into the guarded storage window. Before starting the next group the CPU checks completion and guards, checks the control, writes each record directly and verifies each write count. This is not a power-loss durability guarantee. Each record is nine space-separated eight-digit lowercase hex words: global index, opcode, x, y, OMOD, CLAMP, marker, control, result. The footer is 454e4421 and an eight-digit status. Checker exits 1 for invalid data and 2 for incomplete data.

The only GPU writes are the output words and a completion label inside a private 64 KiB mapping. No threads, network, app changes or settings calls. The completion deadline is two seconds per dispatch, with a second limit of 2000 requested 1 ms sleeps. Failure or timeout stops all subsequent submissions. Any submit, submit-done, timeout, clock (after submit), guard, control or unwritten failure retains the mapping. A valid completion label alone never authorizes release.

Do not assume that a graphics CACHE_FLUSH_AND_INV_TS_EVENT alone waits for compute. Between DISPATCH_DIRECT and EVENT_WRITE_EOP the graphics command stream emits EVENT_WRITE CS_PARTIAL_FLUSH, index 4. Mesa 24.0.0, commit `03ecd8b0a517e528d790a3d252194f7b898d0e8f`, `src/gallium/drivers/radeonsi/si_gfx_cs.c:19-23,104-107,939,1026-1031` treats the explicit event as the compute wait and clears compute_is_busy. `src/amd/registers/gfx7.json:877` gives event 7 and `src/amd/common/sid.h:149-158,295-297` gives the packet encoding. This is public driver evidence, not a native console result.

For the grouped probe only, SURFACE_SYNC precedes every dispatch. The same Mesa revision, `src/gallium/drivers/radeonsi/si_gfx_cs.c:613-640,971-974,1157-1159`, uses SURFACE_SYNC on the GFX7 graphics ring and deliberately leaves bit 31 clear. `src/amd/registers/gfx7.json:9413-9415` puts SH_KCACHE and SH_ICACHE at bits 27 and 29. `src/amd/common/sid.h:146` labels opcode 43 hex deprecated, but the above graphics path still emits it rather than the compute-ring ACQUIRE_MEM. The payload is 28000000 ffffffff 00000000 0000000a.

A synchronous driver call that never returns cannot be interrupted by this module. A final `pending` with no completion is a stop, not a result; do not retry.
