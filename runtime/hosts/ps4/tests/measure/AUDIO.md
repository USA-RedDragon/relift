# PS4 audio controls (no PS5 verdict)

From `runtime/hosts/ps4/tests/measure`, build each **unsigned ET_DYN** separately in a new directory:

```
python3 -B build.py ../../sdk /tmp/state-build audio-state
python3 -B build.py ../../sdk /tmp/ajm-build audio-ajm
```

The existing PS4 user-mode test host must supply `libkernel` and respectively `libSceAudioOut` or `libSceAjm`. Only the console operator runs these. Start a fresh disposable test process per module, with no active audio, and call `relift_test_main` once with a new trusted, private, nonsymlink directory `/data/<name>` (letters, digits, hyphen and underscore only). No system settings, network, microphone, applications or external media. Each module creates only its own fixed `0600` log, refusing overwrite. On any error stop the test process; do not reuse or unload it. The supervisor exits the process on timeout or unsettled submission. Use an independent host watchdog too. Preserve firmware, output route, module hash, return code and the whole log privately. Only entry return 0 plus a complete checked file counts. A `recorded` footer means calls returned, not that the tested behavior matches relift.

```
python3 -B check_audio.py audio-state.txt
python3 -B check_audio.py audio-ajm.txt
```

- `audio-state`: MAIN 512 stereo S16, one silent grain. Require 512 (`rc-le 00020000`) for both output and drain, not zero. A complete file has 72 lines and 1638 bytes. Compare both fills of port/system state and last-output timestamp before playback, after output, after null drain, and the timestamp again after close. `x` is **different from fill**, not proof of a write. Require agreement across fills or report variability. No proof of non-silent levels, route changes or handle reuse. API declarations: [OpenOrbis](https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain/blob/0a1aaf9dd4a92695538bdeb09fb056d06dd11725/include/orbis/AudioOut.h).
- `audio-ajm`: four independent ATRAC9 control jobs, fresh context and instance each time. Compare the [measured controls](../../../../../GAPS.md#ps4-ajm-raw-batch-interface-partial-more-console-probes-needed) `fe7007f0` and `fe700590`, changing only input size from eight to four for each. The eight-byte input has zero extension. Require status/detail `0/0` and `80000004/fffe7960` respectively at eight bytes; the four-byte outcomes are unknown. A complete file has 74 lines and 1052 bytes. A failed start or wait, incomplete trial, changed guard, wrong cursor or failed baseline invalidates the group. Report job status and detail separately from transport. Repeat in another process before inferring a rule. No compressed audio, sample output or raw arena bytes are logged.

These are PS4 questions. Neither PS4 library establishes PS5 AudioOut2 descriptors, work areas, speaker positions, HRTF, latency, attribute padding, queues or routes. PS4 AJM cannot establish PS5 options, batch layout, ticket/error ABI, Opus packet results or codec parity. [PS5 measurements needed](../../../../../GAPS.md#ps5-audioout2-refusals-and-decoder-jobs). Host `test_audio*.c` controls exercise guards and logging only; never count their files as console captures.
