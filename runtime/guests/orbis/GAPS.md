# PS5 SaveDataMemory2 gaps

Only the four initialized calls are behind `RELIFT_ORBIS_ASSUME=save-memory`. Existing measured pre-initialization shapes keep their exact checks. This model does not use game data or claim console ABI parity.

## Sources (facts only)

- [KytyPS5 `libSaveData.cpp`, 569ec04d1a77127c601eed522ad5bba187173f9d](https://github.com/KytyPS5/KytyPS5/blob/569ec04d1a77127c601eed522ad5bba187173f9d/src/libs/libSaveData.cpp), GPL-2.0 ([license](https://github.com/KytyPS5/KytyPS5/blob/569ec04d1a77127c601eed522ad5bba187173f9d/LICENSE)): record layouts, slot/count fields, missing-memory status, Set persistence, and Sync scheduling uncertainty.
- [SharpEmu `SaveDataExports.cs`, c6d304cc3328bad62cb671327ace181110cf2ddb](https://github.com/sharpemu/sharpemu/blob/c6d304cc3328bad62cb671327ace181110cf2ddb/src/SharpEmu.Libs/SaveData/SaveDataExports.cs), GPL-2.0-or-later from the file SPDX header: independent confirmation of Setup user/size/result, Get and Set user/descriptor, descriptor buffer/size/offset, Sync user, success and missing-memory status. Its per-user model does not corroborate per-slot semantics.
- [shadPS4 save-data module, d4d90f3e2d2ae4fe396c881f36c6590278020256](https://github.com/shadps4-emu/shadPS4/tree/d4d90f3e2d2ae4fe396c881f36c6590278020256/src/core/libraries/save_data), GPL-2.0 ([license](https://github.com/shadps4-emu/shadPS4/blob/d4d90f3e2d2ae4fe396c881f36c6590278020256/LICENSE)): predecessor corroboration for slot positions and candidate reserved spans, not proof of PS5 tails.
- [obSCEne, de5efc406319ade18df00654025494804405a7fb](https://github.com/project-oops/obSCEne/tree/de5efc406319ade18df00654025494804405a7fb), MIT OR Apache-2.0: authored probe records show the pre-initialization failures already known to relift. Initialized probes used different record shapes and do not establish a successful ABI or round trip.

## Setup flags and metadata compatibility subset

KytyPS5 `src/libs/libSaveData.cpp:261–262,735–737` names bit 0 `SET_PARAM`, bit 1 `DOUBLE_BUFFER`, and admits any subset of those two bits. It uses bit 1 for aggregate quota accounting (`758–765`), without changing the guest-visible size, and copies an initial param only on a new save with a non-NULL pointer and bit 0 set (`767–780`). The PS4 predecessor names these bits and a separate, unmodeled `UNLOCK_LIMITATIONS` bit (`savedata.cpp:41–45`). Relift accepts flags 0–3 with NULL initial param/icon and zero icon size, persists the flags, and uses its existing work/stage/live journal instead of introducing a second guest-visible buffer or claiming the inferred quota policy.

KytyPS5 lines `817–826,862–887` permit Get/Set param only when bit 0 was set at Setup. A NULL descriptor in Get means metadata-only output; a NULL descriptor with count zero and a non-NULL param in Set means metadata-only replacement. The metadata record is persisted with the same journal generation as data. As in KytyPS5 line `886`, the input mtime is replaced with host Unix time in seconds on Set; a fresh metadata record starts with zero mtime and the compatibility project's default title. Initial metadata and all icon pointers still stop. Relift does not claim the console's canonicalization of string tails or its clock policy.

## Requires a valid authored console probe

- Setup: nullable output and bytes written; options, icon sizing, initial metadata/icon records, actual upper size, first-use fill, resize/shrink behavior and return statuses; result reserved bytes beyond `existedSize`.
- Get / Set: offsets and span alignment/signedness; null and zero-length semantics; bounds and inaccessible pointer error order/codes; maximum transfer length; implicit zero count, scatter stride, allowed counts and atomicity; timestamp semantics, param text normalization, initial param and icons; padding and the Set tail after offset 64 (the predecessor has a different size).
- Sync: option meanings, slot scope, event delivery/content, immediate versus deferred persistence, result precedence, and concurrent operations. Relift's zero-option mode returns only after checking the durable journal state; it does not enqueue an event. Nonzero options stop by name.
- Lifecycle: profile and user authorization, slot range and isolation, access after process restart without a new Setup, termination, interactions with other save APIs, and firmware variation.
- Return codes: `0` and `0x809f0012` for modeled success and unready records are cross-project evidence, not a successful console fixture. A malformed hardware probe has also returned `0x809f0012`; it cannot establish which valid shapes get that result. Unknown conditions stop rather than inventing error numbers.

## Host contract

Setup and Set use journal commits with a pinned host-derived title directory and numeric user/slot key. Sync is a readiness check for already committed writes. The journal's durable marker is the recovery boundary: an interruption before that marker leaves the old generation readable; once a complete new generation is selected by the durable marker, reopening recovers the new generation even before rename completes. Host transaction semantics are not a claim about console power-loss timing.
