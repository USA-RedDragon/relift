# PS5 audio output and decoder jobs

No complete export is claimed. **Partial** covers measured subsets and local models, never console parity. **Opt-in** below means partial only with the exact export name in `RELIFT_ORBIS_ASSUME`; otherwise the call stops. **Refused** includes named stops and unresolved imports. Tests below are authored runtime fixtures in `tests/test_orbis.c`, not console captures. [Probe sources and gaps](../../../GAPS.md#ps5-audioout2-refusals-and-decoder-jobs) distinguish hardware observations from compatibility layouts.

## Legacy output

[Measured roster](../../../docs/coverage/ps5/audio.tsv), [sources and tests](../../../docs/coverage/ps5/audio-notes.md): firmware 13.60, libSceAudioOut only. Match the current HLE table by NID, including Init and GetPortState and two PS4-only names missing from the roster labels. No coverage credit changed. The [public SDK symbol list](https://github.com/ps5-payload-dev/sdk/blob/ca939c8d983adfce23df9d58d803695452424e3b/sce_stubs/libSceAudioOut.c) supplies 63 matching spellings, including 53 previously unlabelled exports. Only names were used. `python3 gen/test_audio_names.py` checks every name against the roster: SHA-1 of the ASCII spelling plus the public Orbis suffix, first eight bytes reversed, unpadded Base64 with `/` replaced by `-`. The 53 additions are diagnostic labels only, not bindings. The remaining 14 stop with library and NID. A name does not establish a signature, HRTF selection, 3D latency, privileges or a result.

NID | Export | Status | Evidence or next measurement
--- | --- | --- | ---
`-00OAutAw+c` | `sceAudioOutGetInfo` | refused | Named stop. Need signature and guarded result.
`-3HTIXaIx7U` | `unknown` | refused | Identify import, signature and guarded result.
`08MKi2E-RcE` | `sceAudioOutSetHeadphoneOutMode` | refused | Named stop. Need signature and guarded result.
`0TfjSulCV2A` | `sceAudioOutExClose` | refused | Named stop. Need signature and guarded result.
`1YO1ZDQXErs` | `sceAudioOutEnable3DAudioForUser` | refused | Named stop. Need signature and guarded result.
`2iP1vI69aLE` | `sceAudioOutSetCaesarVolume` | refused | Named stop. Need signature and guarded result.
`38tFulGgeWI` | `sceAudioOutSysGetOutputInfo` | refused | Named stop. Need signature and guarded result.
`4055yaUg3EY` | `sceAudioOutMasteringSetParam` | refused | Named stop. Need signature and guarded result.
`4UlW3CSuCa4` | `sceAudioOutExPtOpen` | refused | Named stop. Need signature and guarded result.
`6X6dp+07h4U` | `sceAudioOutExOpen` | refused | Named stop. Need signature and guarded result.
`6pN5vwWUIU0` | `unknown` | refused | Identify import, signature and guarded result.
`87IcZgIbuxQ` | `unknown` | refused | Identify import, signature and guarded result.
`8By20nPynEo` | `sceAudioOutSetPadSpkVolume` | refused | Named stop. Need signature and guarded result.
`DsST7TNsyfo` | `sceAudioOutExPtGetLastOutputTime` | refused | Named stop. Need signature and guarded result.
`G7xphg9tZlg` | `sceAudioOutSysGetMonitorInfo` | refused | Named stop. Need signature and guarded result.
`GTP5C2Wvrhs` | `sceAudioOutSetPadJackVolume` | refused | Named stop. Need signature and guarded result.
`GrQ9s4IrNaQ` | `sceAudioOutGetPortState` | partial, opt-in | [PS5 main selectors 0 and 1](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261014-004800.log#L6671-L6683) change 15 bytes in a 16-byte extent, preserving byte 3 under one fill. The [probe](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/src/probe/sections/media.c#L1514-L1567) discards the result. Zero success is a local assumption based on PS4, not a PS5 measurement. Verify a second fill, the return, selector 2 PCM and state after output or route changes.
`HkXJ7FFaQK8` | `sceAudioOutExGetOutputInfo` | refused | Named stop. Need signature and guarded result.
`I3Fwcmkg5Po` | `sceAudioOutGetFocusEnablePid` | refused | Named stop. Need signature and guarded result.
`JfEPXVxhFqA` | `sceAudioOutInit` | partial | Once per profile; repeat code secondhand. Capture first/repeat and reset.
`KI9cl22to7E` | `sceAudioOutSetMainOutput` | refused | Named stop. Need signature and guarded result.
`MGkAS4ncQ90` | `sceAudioOutSysOpen` | refused | Named stop. Need signature and guarded result.
`MapHTgeogbk` | `sceAudioOutPtClose` | refused | Named stop. Need signature and guarded result.
`O3FM2WXIJaI` | `sceAudioOutChangeAppModuleState` | refused | Named stop. Need signature and guarded result.
`PhnNN0UEV6Y` | `sceAudioOutExGetMonitorInfo` | refused | Named stop. Need signature and guarded result.
`Ptlts326pds` | `sceAudioOutGetLastOutputTime` | refused | PS4 only. Measure the clock and drain boundary.
`QOQtbeDqsT4` | `sceAudioOutOutput` | partial | Authored PCM and drain; measure native blocking and underrun.
`R5hemoKKID8` | `sceAudioOutGetSystemState` | refused | PS4 only. Guard PS5 record length and reserved bytes.
`RVWtUgoif5o` | `sceAudioOutMasteringTerm` | refused | Named stop. Need signature and guarded result.
`RqmKxBqB8B4` | `sceAudioOutGetInfoOpenNum` | refused | Named stop. Need signature and guarded result.
`TRbUbU6biKg` | `sceAudioOutExGetLastOutputTime` | refused | Named stop. Need signature and guarded result.
`Tf9-yOJwF-A` | `sceAudioOutSysGetHdmiMonitorInfo` | refused | Named stop. Need signature and guarded result.
`USQ4wGz2B9M` | `sceAudioOutSetChatBalance` | refused | Named stop. Need signature and guarded result.
`VcE+gXSwFXI` | `sceAudioOutExConfigureOutput` | refused | Named stop. Need signature and guarded result.
`W+ZjdeG-NYg` | `unknown` | refused | Identify import, signature and guarded result.
`WBAO6-n0-4M` | `sceAudioOutAttachToApplicationByPid` | refused | Named stop. Need signature and guarded result.
`WOfIge9NmBA` | `unknown` | refused | Identify import, signature and guarded result.
`WPxhKNBAzis` | `unknown` | refused | Identify import, signature and guarded result.
`WprqEZQd8e0` | `sceAudioOutAssignHRTF` | refused | Named stop. Need signature and guarded result.
`X7Cfsiujm8Y` | `sceAudioOutSetUsbVolume` | refused | Named stop. Need signature and guarded result.
`Xcj8VTtnZw0` | `sceAudioOutExSystemInfoIsSupportedAudioOutExMode` | refused | Named stop. Need signature and guarded result.
`Y3lXfCFEWFY` | `sceAudioOutGetHandleStatusInfo` | refused | Named stop. Need signature and guarded result.
`Y9dp33ukU-8` | `unknown` | refused | Identify import, signature and guarded result.
`YV+bnMvMfYg` | `sceAudioOutSysHdmiMonitorInfoIsSupportedAudioOutMode` | refused | Named stop. Need signature and guarded result.
`YZaq+UKbriQ` | `sceAudioOutPtGetLastOutputTime` | refused | Named stop. Need signature and guarded result.
`ZGnhfsIVeTs` | `unknown` | refused | Identify import, signature and guarded result.
`ZRVeKvNn4VI` | `unknown` | refused | Identify import, signature and guarded result.
`ae-IVPMSWjU` | `sceAudioOutSetRecMode` | refused | Named stop. Need signature and guarded result.
`b+uAV89IlxE` | `sceAudioOutSetVolume` | partial | Authored channel gains; measure masks, clipping and ramp.
`c7mVozxJkPU` | `sceAudioOutGetSimulatedBusUsableStatusByBusType` | refused | Named stop. Need signature and guarded result.
`cJrYXu-MqFk` | `sceAudioOutArbitrationInitialize` | refused | Named stop. Need signature and guarded result.
`cg84SbpLeac` | `unknown` | refused | Identify import, signature and guarded result.
`ekNvsT22rsY` | `sceAudioOutOpen` | partial | Selected rates and formats; measure other grains, routing and limits.
`iMTLCDuquQk` | `sceAudioOutEnable3DAudioByArbitration` | refused | Named stop. Need signature and guarded result.
`jEcHKuQ4k8I` | `unknown` | refused | Identify import, signature and guarded result.
`ktdp5iauPQc` | `sceAudioOutSysConfigureOutput` | refused | Named stop. Need signature and guarded result.
`lyHeaetMYXg` | `unknown` | refused | Identify import, signature and guarded result.
`oPLghhAWgMM` | `sceAudioOutGetSimulatedHandleStatusInfo2` | refused | Named stop. Need signature and guarded result.
`oRJZnXxok-M` | `sceAudioOutSysConfigureOutputMode` | refused | Named stop. Need signature and guarded result.
`ol4LbeTG8mc` | `sceAudioOutDetachFromApplicationByPid` | refused | Named stop. Need signature and guarded result.
`pKY2S4K-6Mg` | `sceAudioOutSysClose` | refused | Named stop. Need signature and guarded result.
`pWmS7LajYlo` | `sceAudioOutGetSimulatedHandleStatusInfo` | refused | Named stop. Need signature and guarded result.
`pek-5zY48RE` | `unknown` | refused | Identify import, signature and guarded result.
`qLpSK75lXI4` | `sceAudioOutOpenEx` | refused | Named stop. Need signature and guarded result.
`r+qKw+ueD+Q` | `sceAudioOutMasteringGetState` | refused | Named stop. Need signature and guarded result.
`r1V9IFEE+Ts` | `sceAudioOutExConfigureOutputMode` | refused | Named stop. Need signature and guarded result.
`r5LqvBxfG+0` | `unknown` | refused | Identify import, signature and guarded result.
`rho9DH-0ehs` | `sceAudioOutSetVolumeDown` | refused | Named stop. Need signature and guarded result.
`s1--uE9mBFw` | `sceAudioOutClose` | partial | Queued close waits; measure playback boundary and handle reuse.
`w3PdaSTSwGE` | `sceAudioOutOutputs` | partial | One PCM descriptor; measure mixed ports, null drains and errors.
`wVwPU50pS1c` | `sceAudioOutSetMixLevelPadSpk` | refused | Named stop. Need pad gain ABI and physical output.
`wZakRQsWGos` | `sceAudioOutExGetSystemInfo` | refused | Named stop. Need signature and guarded result.
`xOZLTgIzN-M` | `sceAudioOutSetAllMute` | refused | Named stop. Need signature and guarded result.
`xX4RLegarbg` | `sceAudioOutMasteringInit` | refused | Named stop. Need signature and guarded result.
`xjjhT5uw08o` | `sceAudioOutExPtClose` | refused | Named stop. Need signature and guarded result.
`xyT8IUCL3CI` | `sceAudioOutPtOpen` | refused | Named stop. Need signature and guarded result.
`y2-hP-KoTMI` | `sceAudioOutSysGetSystemInfo` | refused | Named stop. Need signature and guarded result.

## AudioOut2

This and the job tables cover PS5/both entries from `hle_libraries.tsv`, not a complete firmware export census. See `orbis_ps5_audio2_*`, `orbis_ps5_speaker_array_sizes_match_only_six_probed_tuples` and the [local model](../../../GAPS.md#ps5-audioout2-local-main-output). A successful local mix does not identify the console's speaker layout or queue.

The opt-in attribute parser uses a 32-bit id, four bytes of padding, then a 64-bit value pointer and 64-bit size. [The port probe](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/src/probe/sections/base.c#L4442-L4459) uses that record with zero padding. Nonzero upper halves on otherwise valid context rows were reported by the runtime lane. Sharing the stride and ignoring padding are local ABI inferences, not console results. Vary the upper word independently for context and port before promoting either.

Export | Status | Evidence or next measurement
--- | --- | ---
`sceAudioOut2Initialize` | partial | First and repeat; verify reset lifetime.
`sceAudioOut2ContextResetParam` | partial | One default record; guard its extent on other firmware.
`sceAudioOut2ContextQueryMemory` | partial | Two measured tuples. Other accepted sizes are local; measure alignment and formula.
`sceAudioOut2ContextCreate` | partial | One measured zero handle; verify work writes, capacity and reuse.
`sceAudioOut2ContextSetAttributes` | partial, opt-in | Recognizes selected widths; measure effects and validation order.
`sceAudioOut2ContextAdvance` | partial, opt-in | Drains a local clock; measure blocking and native cursor changes.
`sceAudioOut2ContextPush` | partial | Empty-request refusal only by default; verify resolved alias, valid descriptors and queue depth. Local mix is opt-in.
`sceAudioOut2ContextDestroy` | partial, opt-in | Empty context only; measure live-user and pending cases.
`sceAudioOut2UserCreate` | partial | [Zero selector and null output](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261014-004800.log#L17971-L17986) return `0x80268001` after initialization. Local identities require opt-in; verify selectors, object layout and capacity.
`sceAudioOut2UserDestroy` | partial | [Zero handle](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261014-004800.log#L17497-L17508) returns `0x80268010` after initialization. Local ownership requires opt-in; measure outstanding ports and reuse.
`sceAudioOut2GetSpeakerArrayMemorySize` | partial | Six observed tuples; probe additional layouts.
`sceAudioOut2GetSpeakerInfo` | partial, opt-in | [Flags 0 and 1](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261018-gt14-census.log#L54-L61) changed 80 bytes of a 256-byte `cc` fill. Only 16 bytes were logged (words 0,3,0,0). The remaining 64 bytes are still local stereo data. Measure all bytes, routes and exact write mask.
`sceAudioOut2SpeakerArrayCreate` | partial | Zero-block refusals; exact opt-in also admits a readable pair of positions with correction disabled. The stereo model needs guarded success and ownership proof.
`sceAudioOut2SpeakerArrayDestroy` | partial, opt-in | Local handle only; probe invalid and attached arrays.
`sceAudioOut2Set3DLatency` | partial, opt-in | Selector checks; no proof of latency units or effect.
`sceAudioOut2PortCreate` | partial, opt-in | [36 mono object handles](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261018-gt14-census.log#L1803-L1926) from `0x80000000` with [selector 255 and 56-byte descriptors](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/src/probe/sections/base.c#L4385-L4424). The setup did not verify context creation. This is not a capacity, spatial rendering or timing measurement.
`sceAudioOut2PortGetState` | partial, opt-in | Model record; guard state before and after push and disconnection.
`sceAudioOut2PortSetAttributes` | partial, opt-in | [Empty list on idle 0x800](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261018-gt14-census.log#L85-L98) and [invalid handle with null PCM](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261018-gt14-census.log#L1924) return `0x80268001`. The [selection](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/src/probe/sections/base.c#L778-L816) used the eight-channel port because the stereo handle was zero. The all-fill nonempty record is not a general error oracle. Measure pointer lifetime and channel order.
`sceAudioOut2PortDestroy` | partial, opt-in | Last-port drain; verify pending buffers, invalid handles and busy precedence.

### Output routes and pacing (local model, not console timing)

API and type | Accepted PCM at 48 kHz | Destination
--- | --- | ---
Legacy AudioOut 0, 1 | S16 mono/stereo (0/1), float mono/stereo (3/4) | Separate host streams with per-channel volume.
Legacy AudioOut 4 | S16 or float mono (0/3) | Duplicated to the controller via the core pad stream; warns and drops if unavailable. Legacy type 3 is not accepted.
AudioOut2 0 | Stereo float `0x200`, stereo S16 `0x201`, eight-channel float `0x800`; flags 2 | Shared stereo mix. Eight-channel input adds half center, side and rear per side, omitting LFE.
AudioOut2 `0x100` | Mono float `0x100`, flags 0 | Same mix, both sides or selected ambisonic projection. The measured context shape requires user selector 255 here.
AudioOut2 3 | Mono float `0x100`, flags 0 | Alternate local contexts only. Exact `AudioOut2PadSpeaker` in `RELIFT_ORBIS_ASSUME` mixes pending type 3 grains with their gains, clips once to S16 and duplicates to the core controller stream, never to main.
AudioOut2 4, 6 | Mono float `0x100`; 6 also stereo float `0x200`; flags 0 | Alternate local contexts only. No modeled output device.

Legacy open (index zero, 1–4096 frames) returns a positive handle; output returns a grain in frames, waiting for the previous deadline before a new write. A single null output drains with a host timeout. PS5 close drains submitted non-pad audio and returns zero.

AudioOut2 still needs the individual API opt-ins above. Create writes a handle (zero can be valid) and returns zero. Attribute 0 copies one context grain per port; a second pending grain stops. A valid Push returns zero and consumes the pending grains. Both flag values 0 and 1 use the same wait: at most one main grain outstanding before enqueue. A peripheral submission also waits through one game-clock grain, rounded up to nanoseconds, shared across peripherals. Peripheral-only pushes do not write silence to main. Advance and last-port destruction wait for the main clock and peripheral deadline, not hardware confirmation of speaker playback. Queue mutations during a wait can return `0x80268007`.

Without a route, Push stops by port type unless `AudioOut2DiscardPeripheral` explicitly allows paced discard. Discard alone never opens the pad. With both controls, type 3 tries the speaker first; a failed core write or a timed-out worker warns and permits continuation. With only the speaker control, that failure stops by name. A timed-out callback may still complete late. A successful write means delivery to the backend, not proof of audible output. The peripheral state record remains zero, even on a successful write.

`orbis_ps5_audioout_host_stalls_and_headless_cadence` exercises blocked write, queue query, unpause and close, plus six 512-frame grains through null output. `orbis_ps5_audio2_blocked_write_releases_the_guest_and_keeps_pcm` checks that a late write retains the original samples while later pushes advance. The 250 ms callback limit is host policy, not a PS5 value. A timed-out stream stays muted; the worker owns its copy and device until the callback returns and close completes. A permanently stuck worker holds one of 32 slots; no unsafe cancellation or reuse. Ordinary null playback keeps 48 kHz timing. Alternate strict profiles still require real output; peripheral discard is not playback. Opening uses the shared core deadline.

## AJM

[Conflicting initialization evidence and Opus sources](../../../GAPS.md#ps5-ajm-batch-initialization-small-needs-a-console-probe). `orbis_ps5_ajm_opus_two_guest_threads_match_reference` compares mono/stereo with libopus, including a short result path and a retry. The model consumes length-prefixed family-zero packets through `rl_opus_*`. Without libopus it stops at instance creation. Codec registration does not prove decoding. There is no PS5 contract here for MP3 reservoir continuity, ATRAC9 initialization/superframes or AAC raw versus ADTS, profile and SBR rate. Capture per-job consumed/written bytes, sample history, PCM and error detail before connecting shared decoders. PS4 ATRAC9 tests do not establish PS5 behavior.

Export | Status | Evidence or next measurement
--- | --- | ---
`sceAjmInitialize` | partial | Zero options, four-byte ID; [null destination with zero options](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261014-004800.log#L17804-L17816) returns `0x80930005` in the [all-zero census](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/src/probe/sections/census.c#L605-L621). Option 4 alone under the exact opt-in reuses the zero-option allocator. Its meaning and failure writes remain open.
`sceAjmFinalize` | partial, opt-in | Idle context; need live-job behavior and ID reuse.
`sceAjmModuleRegister` | partial | First codec zero registration; Opus opt-in. Probe duplicate and unsupported codecs.
`sceAjmModuleUnregister` | refused | Measure idle versus active module and missing registration.
`sceAjmInstanceCreate` | partial, opt-in | Mono/stereo Opus; measure flag fields, limits and failure writes.
`sceAjmInstanceDestroy` | partial, opt-in | Idle only; measure queued jobs and stale IDs.
`sceAjmBatchInitialize` | partial, opt-in | Compatibility record conflicts with reported arena writes; guard both.
`sceAjmBatchJobInitialize` | partial, opt-in | 12-byte prefix; measure mapping extensions and failed reconfiguration.
`sceAjmBatchJobClearContext` | partial, opt-in | Authored history reset; measure counters and pending output.
`sceAjmBatchJobDecode` | partial, opt-in | Multi-packet model; measure final packet truncation and partial output.
`sceAjmBatchJobDecodeSingle` | partial, opt-in | One packet, 24-byte model result; guard both ends and measure extra input, error and cursor.
`sceAjmBatchJobDecodeSplit` | partial, opt-in | Bounded spans; measure split cursors, aliases and output edges.
`sceAjmBatchStart` | partial, opt-in | Executes synchronously; measure publication order, tickets and error record.
`sceAjmBatchWait` | partial, opt-in | [GT03](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261018-gt14-census.log#L2620-L2625) waited on the unchanged fill word after a failed start: `0x80930004`, 32 bytes untouched. [Probe](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/src/probe/sections/wave2_checks.inc#L4684-L4725) used third word zero, fifth 0 or 30. Apply to unissued nonzero tickets only in the local monotonically numbered model. No inference about timeout units, collected tickets, job status or PCM.
`sceAjmBatchCancel` | refused | Need PS5 cancel race and post-cancel results.
`sceAjmBatchJobControl` | refused | Need flag combinations and sideband extent.
`sceAjmBatchJobRun` | refused | Need command encoding and sideband layout.
`sceAjmBatchJobRunSplit` | refused | Need scatter/gather lifetime and command encoding.
`sceAjmBatchJobSetGaplessDecode` | refused | Measure skip and end counters across jobs.
`sceAjmBatchJobGetResampleInfo` | refused | Guard result and compare actual rates.
`sceAjmBatchJobSetResampleParameters` | refused | Measure ratio convention and reset.
`sceAjmBatchJobSetResampleParametersEx` | refused | Measure extended flags and history.
`sceAjmBatchJobGetStatistics` | refused | Need write mask and per-context counters.

## ACM

`orbis_ps5_acm_create_requires_exact_opt_in_and_writes_four_bytes` and `orbis_ps5_acm_unimplemented_calls_never_report_success` cover identity and refusals, not DSP.

Export | Status | Evidence or next measurement
--- | --- | ---
`sceAcmContextCreate` | partial, opt-in | Local ID only; measure native allocation and errors.
`sceAcmContextDestroy` | refused | Need lifetime and queued-job behavior.
`sceAcmBatchStartBuffers` | refused | Need serialized buffer format and ticket writes.
`sceAcmBatchWait` | refused | Need completion, timeout units and error layout.
`sceAcm_FFT` | refused | Need strides, direction, scale and numerical oracle.
`sceAcm_ConvReverb_SharedInput` | refused | Need partition, gain, overlap and history traces.