# Sega CD BIOS probes

These probes contain only authored 68000 code and synthetic disc data. They call BIOS entries via normal 68000 code; they neither replace the calls nor copy firmware code. The Rust E2E uses an authored boot ROM, so its result establishes the call and reporting path, not the correctness or compatibility of an original BIOS.

For a local comparison on a PC with an authorized BIOS and a locally built `relift` CLI:

```
python3 scripts/segacd/abi_probe.py run /path/to/owned-bios.bin /private/output --relift /path/to/relift
```

Standard output contains only entry IDs and outcomes. On failure, standard error identifies the group and stage (`import`, `build`, `run`, or `no report`) without subprocess output, paths, or firmware data. Import, build, and run each have a 600-second timeout by default; adjust it with `--timeout-seconds`. Use a new output folder or one without `results.tsv`; an existing result file or symlink is never overwritten. The output folder holds `results.tsv` with the same fields. Firmware-dependent builds, scratch saves and RAM dumps stay in a temporary subdirectory on the PC and are removed on normal completion. Do not send the build or dump to another host. Exit 0 means all entries pass; exit 1 means a completed comparison mismatched; exit 2 means at least one entry is unresolved and none mismatched. An original BIOS that does not hand off to this authored IP/SP yields unresolved, not an authored-fixture pass. The original handoff is not yet demonstrated by this probe.

Each compact big-endian 24-byte record holds a 1-based case ID, D0, D1, A0, A1, SR sampled immediately after return, a stack-match byte in a word, and the `$A55A` completion word. Repeated cases use distinct numeric IDs and fold to the same public row ID. A successful data-only comparison checks masked fields and stack, never registers or CCR that the contract leaves unspecified. A call with no defined returned fields needs separate observation of its side effect to count.

| Group | Current runnable evidence | What a real run would still need |
|---|---|---|
| CD-BIOS selectors | `cdbios.json` invokes CDBCHK, CDBSTAT, CDBTOCREAD (data, audio and missing), CDCSTOP, CDCSTAT and CDCREAD (no sector), SCDINIT, and SCDREAD/SCDPQ/SCDPQL (not ready). | TOC outputs need a successful original handoff and verified disc layout. CDBCHK needs both busy and complete; CDBSTAT needs status block contents; CDCSTOP needs a state transition; CDC readiness and subcode also need positive data cases. |
| Backup RAM and disc boot selectors | No grouped probe in this patch. | For Backup RAM, file and format results on a disposable save; for disc boot, polling at the documented cadence and observable completion on the selected media. |
| Main CPU utilities, transfers, vector stubs and callbacks | No grouped probe in this patch. | Utility side effects, transfer targets, per-event entry markers, and documented stack or return state. |

Conventions are sourced per case in the JSON from the Sega Mega-CD BIOS Manual (proprietary; interface facts only), and cross-checked with the MIT-licensed Megadev API definitions at `7a7246c14b845ad2f1bd3c7d73afb04cf67d83ef`. The probe and authored dispatcher contain no code from those sources.
