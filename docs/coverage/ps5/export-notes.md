# What the PS5 library meter counts

The [firmware 13.60 census](https://github.com/orbkit-dev/orbdata/tree/8ae46faa555b8ed32c384b4e7059694747d5f60d/measured/ps5) contains 42 measured library namespaces. Its [producer](https://github.com/orbkit-dev/orbatlas/blob/f30e5011f15cf94c83f9d506b6c6165e597a7778/crates/atlas-measure/src/ingest.rs#L579-L643) takes **every function export in the requested namespace** and keys the result by NID. The library name matters: the containing module may have a different name or export several namespaces. An unknown name is not a reason to omit a function. A call observed in another image is not an export roster.

The eight-area meter uses each of the 5,482 function IDs once:

- **Graphics API:** 248 `libSceAgc` and 119 `libSceAgcDriver` functions. This measures exported entry points, not packet opcodes, inline helpers, shader instructions or other firmware. The [OpenAGC ABI](https://github.com/OpenAGC/OpenAGC/tree/3c7e8072f0d7684e930454794fd5c02056946d73) and [homebrew stub proposal](https://github.com/ps5-payload-dev/sdk/issues/69) describe subsets; neither supplies the denominator.
- **Audio:** the 77 legacy `libSceAudioOut` functions already in `audio.tsv`.
- **OS libraries:** 5,038 other functions, including `libkernel` imports distinct from raw syscall numbers. In addition, all 245 existing `libraries.tsv` module rows remain in the same area. A module row measures the whole module, not one more exported function. It stays missing or partial even if all known individual calls work, until the entire module is verified. This preserves unmeasured modules without pretending to know their sizes. The resulting share is not an estimate of the fraction of all console functions that work.

## Updating the roster

From the repository root, with a checkout of orbdata at the revision in `exports.tsv`:

```sh
python3 runtime/guests/orbis/gen/ps5_exports.py /path/to/orbdata > /tmp/ps5-exports.tsv
diff -u docs/coverage/ps5/exports.tsv /tmp/ps5-exports.tsv
python3 runtime/guests/orbis/gen/test_ps5_exports.py
```

Only `measured/` and `names/` from orbdata are used, under the [Unlicense](https://github.com/orbkit-dev/orbdata/blob/8ae46faa555b8ed32c384b4e7059694747d5f60d/README.md#licence). Labels come from matching relift and public spellings by NID, independent of which profile binds them. `runtime/guests/orbis/gen/agc_names.txt` adds spellings matched to firmware NIDs from the pinned OpenAGC revision above (`include/{agcdriver,agc_nids,agc_re,agc_cb}.h`, `src/{game_compat,cb_builders}.c`). These labels do not register handlers or imply API coverage. The roster fingerprint covers the sorted `namespace:NID` lines including audio, each terminated by LF. When changing the pin, review the namespace and audio splits before updating the fingerprint and area tests.

## Reviewing a handler

Check the PS5 binding, not just the spelling. Mark the implementing file in `../marks.tsv`. Diagnostic-only stops remain missing. A limited return path, offline model, opt-in or guessed ABI is partial in `notes.tsv`, including when a test exercises that path. A tested local contract such as disconnected network polling does not establish the full export contract. For credit, review all documented behavior and error paths, add a `coverage-test` mark for the exercising test and remove the partial note. Code without test evidence still earns nothing.
