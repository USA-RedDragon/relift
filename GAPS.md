# Open work

Work contributors can pick up, grouped by area. Relift accepts inputs such as executables, libraries and test programs. An entry describes what is missing, why it matters, where to start and how to check a fix. A guest or feature can have working code and still have gaps. The list is not a support table: see the [README](README.md) and [coverage](docs/reference/coverage.md) for what works. Recheck the current code before starting; an entry marked **check first** needs a test or a closer look before it needs a fix.

## How to claim a gap

Open an issue or use the existing one. Name the gap by its heading and say what you plan to change and how you will check it. Wait for the maintainer before starting anything marked medium or large or listed under [Coordinate first](#coordinate-first). A small fix marked **good first issue** can go straight to a PR if no one has claimed it and it does not touch work listed below.

Sizes: **small** is under about 300 changed lines or a few days' work, **medium** is up to about 1,500 lines, **large** is more, usually in several PRs.

The rules in [CONTRIBUTING.md](CONTRIBUTING.md) apply: exact behavior, no per-title fixes, and zero interpreted guest instructions at run time. Use synthetic or suitably licensed public inputs; check their licenses and pin fetched fixtures by hash. Do not commit retail code or data. Read the [licensing guide](docs/project/license.md) before adding third-party code or fixtures. Keep CI jobs under 15 minutes; split a job or speed it up rather than raising its limit.

## Coordinate first

These areas have active work. Open an issue and wait for the maintainer before changing them, even for a small fix.

| Area | Where |
|---|---|
| Native launcher builds, process control and updates | `launcher/src/`, `launcher/tests/` |
| Nintendo DS browser builds and gameplay | `launcher/web/`, `runtime/host/wasm/`, `runtime/guests/nds/` |
| Managed build tools and native library output | `relift/src/library.rs`, `relift/src/resources.rs`, `relift/src/xlate.rs`, `core/build/`, `launcher/src/components/` |
| Runtime packages, notices and package checks | `relift/licenses/`, `launcher/licenses/`, `scripts/ci/package_notices.py` and the release workflows |

Also coordinate before editing [PowerPC estimates](cpus/ppc/SPEC.md), the R5900 multiply, divide and root arithmetic fragments in `cpus/mips/gen/r5900-fpu.sail`, PS1 SPU voice code or [GBA bus contention](runtime/guests/gba/NOTICE). Read the code and notices for the provenance of those implementations and their calibration data. The separate [Mednafen development oracle](check/oracle/mednafen/README.md) retains its GPL-2.0-or-later patch.

## Index

| Area | Entries |
|---|---|
| [Console captures wanted](#console-captures-wanted) | Hardware questions and authored test starting points |
| [1. Guests](#1-guests) | Platform gaps, including format-only, planned and runnable guests |
| [2. CPU and GPU translators](#2-cpu-and-gpu-translators) | Instruction lifting, shader translation and graphics APIs |
| [3. Runtime and hosts](#3-runtime-and-hosts) | Native hosts (including PS4 for GameCube), browser gameplay, presentation and packaging |
| [4. Player features](#4-player-features) | Anti-aliasing, upscalers, save states, input, settings, menus and the launcher |
| [5. Tooling, CI and docs](#5-tooling-ci-and-docs) | Test ROMs, CI and package checks, build tools, commands and docs |
| [6. New guests](#6-new-guests) | How to propose platforms not listed above |

---

## Console captures wanted

Use an authored test and synthetic inputs. Report the model and board revision, firmware where relevant, region or video mode, peripherals, exact test and control runs, and raw results. Include the timebase for traces and the capture conditions for optical and electrical measurements. Keep unit identifiers and private data out of the report. A host fixture is useful even if it has not been packaged as a console test; do not treat it as a hardware result.

| Console | Useful capture | Test starting point |
|---|---|---|
| Watara Supervision | Stock LCD tones, fetch wrap and wide stride, unmapped reads, LCD/DMA phase, and stereo DAC levels | [Build and run the Supervision probes](guests/supervision/tools/probes/README.md). The generator builds all five test families. |
| Game Boy and Game Boy Color | Unused-area readback by model, STOP and clock-switch edges, link timing and optical IR decay | The public Mooneye and SameSuite cases listed under [Game Boy coverage](docs/coverage/gb/). A physical link or optical test needs an authored peer or stimulus. |
| Game Boy Advance | Bus contention and prefetch edges, BIOS timing and display green swap | The [console timing test vectors](runtime/guests/gba/tests/console_timing.h) and public cases under [GBA coverage](docs/coverage/gba/). Add a hardware routine for the chosen unmeasured edge. |
| Nintendo 64 and 64DD | Joybus accessory replies, CPU and RSP interlocks, RDP/VI and audio timing, and drive command and buffer-manager IRQ order | Use the public tests listed under [N64 coverage](docs/coverage/n64/) and the [synthetic runtime fixtures](runtime/guests/n64/tests/). A fixture for the host does not by itself run on a console. [Open coverage rows](#open-coverage-rows). |
| Genesis / Mega Drive | Serial port edges, unread-byte and TH interrupt order, delayed controller replies, VDP boundary behavior, bus ownership and FM timing | [Build the serial/IRQ cartridge](docs/coverage/genesis/probes/serial-irq.md) for serial and TH. The [Genesis test inventory](docs/coverage/genesis/) distinguishes other host fixtures from hardware evidence. [All rows that need a console](#rows-that-need-a-console-57-rows-medium-per-group). |
| Sega CD / Mega-CD | Fast forward, rewind and track skip responses, CD-DA rate and de-emphasis, decoder errors and ASIC dot timing on authored media | [What each Sega CD row needs](#sega-cd-non-bios-hardware-and-input-gaps). The synthetic boot and disc fixtures in `relift/tests/e2e_segacd.rs` are host tests; a physical drive test needs authored media with known tracks and the corresponding command routine. |
| Nintendo DS and DSi | DS rendering underflow and wireless timing; DSi clock switches, NDMA contention, slot IRQs, camera and audio FIFO timing, and storage/SDIO latency | [DS coverage and suite inventory](docs/coverage/nds/) and `runtime/guests/nds/tests/` provide public test references and host fixtures. Prepare a console version for the selected DSi edge. |
| Nintendo 3DS | Port and session ordering, timer pulses, initial thread affinity and own-process heap aliases; PICA200 behavior at command boundaries | [3DS hardware verification cases](docs/coverage/3ds/NEEDS-HARDWARE.md) and `relift/tests/e2e_3ds_geometry.rs`. Report inaccessible calls as such; use ordinary authorized homebrew. |
| Neo Geo Pocket | `CPIR`/`CPDR` interrupt ordering and work RAM sentinels across HALT | Use the [Neo Geo Pocket coverage notes](docs/coverage/ngp/notes.tsv) and the fixtures described in its section below. A console timing sweep is still needed. |
| PlayStation | Scanline and timer edges, CD audio and drive events, and DMA arbitration | Existing [PlayStation runtime fixtures](runtime/guests/ps1/tests/) give synthetic starting cases. Run equivalent authored console tests and record register reads and IRQs together. |
| GameCube and Wii | DSP task timing from handoff to completion | Start with the DSP task fixtures in `runtime/guests/gc/tests/` and the GameCube section below. |
| Wii U | Latte color rounding and interpolation near input boundaries | Start with the programmable cases listed in the Wii U section below. Record raw target values, not screenshots. |
| Xbox 360 | Xenon floating-point results at rounding and exceptional-value boundaries | See the Xenon translator section below for the reference cases. Report raw result bits, operands and modes. |
| Switch and Switch 2 | Unbound vertex attributes, texture-object comparison and shading-rate output | See the isolated command tests in the Switch and Switch 2 sections below. A host GPU run does not give a console answer. |
| PlayStation 5 | AGC command and flip behavior, wave and export boundaries, and measured return layouts for specific API calls | The [PS5 coverage notes](docs/coverage/ps5/notes.tsv) distinguish authored fixtures and known answers from unresolved behavior. Use only authorized native test programs. |
| PlayStation 5 | FAST geometry amplification | `lower_ps5_fast_wave64` accepts only explicit one- or two-wave groups with supplied lane-zero v5 and one output triangle. Console wave count, input mapping and v5 remain unproved. Check live user registers, buffer snapshots, allocation, output order and stage linkage before enabling a catalog or runtime caller. Never replay factor 128 as ordinary vertex state. |
| PlayStation 5 | Conditional PIX1 fragments | The [detached inventory](guests/orbis/stage/src/shaders/graphics/pix1.rs) checks authored envelopes only. Join the pixel emitter and prove module identity, linked launch, immutable inputs, private completion and fault-free publication before any runtime selection. Compare ordinary successes byte for byte and count conditional programs separately. |
| PlayStation 5 | FAST factor-one slot budgets | `emit_unit_keyed` checks separate declared and reserved vertex and primitive limits. Match all four to a sealed group and both module keys before selecting a worker count. The default physical ceiling is not a reservation. Input order, cross-wave visibility, output order and a real launch remain unproved. |
| PlayStation 5 | FAST factor-one authored clip | `UnitClip` assumes POS1.x maps to clip distance zero. It checks only one plane and no PARAM inputs. Console controls, values and clipping are unmeasured. Keep the POS0 pin, matcher and private draw closed to this ABI until the linked header, entry rows, pixel pin, device and record are checked together. |
| PlayStation 5 | FAST unit position pairs | [Conditional compiler](gpus/amdgpu/tests/fast_aot_body/unit_positions.rs) only: acyclic same-block POS1 before POS0, or POS0 before POS1.xy, exact clip-only controls, DONE last. Keep site order and select planes by target. No live clip or lane proof; require matching PS, host limits and clip support. Indexed VGPRs need bounded M0 with ready aliases; pending VM destinations still require retirement. |
| PlayStation 5 | FAST Wave64 end waits | Conditional geometry keeps checked reads at issue even if their destinations die at `S_ENDPGM`. Early reads, clobbers, writes to live export sources and undrained LDS stores still stop translation. This proves neither input grants nor a launch configuration. |
| PlayStation 5 | FAST typed image views | Conditional geometry requires pinned single-level identity RGBA8, integral relative array layers or projected cube faces, and exact matching sampler records. The point host refuses the new classes. Prove typed resources, inert slots, limits and lifetime before binding; comparison, A16, array fetch, stores and cycles remain outside this proof. |
| PlayStation 5 | FAST physical lanes | Conditional Wave64 handles unmodified VOP3 READLANE and WRITELANE with fixed physical selectors only. Dynamic selectors, literal forms, ambiguous high halves and writes racing an outstanding memory result or export still stop. Prove selector coverage on every path before extending. |
| PlayStation 5 | FAST post-barrier loops | Conditional Wave64 only: disjoint loaded SCC0 pretests with a waited immutable limit, at most 64 turns each, no repeated LDS or output effects. Worker faults stop publication. No cyclic v1 catalog or point launch: prove the live root pairs, immutable bindings, waits, group and draw ownership before enabling either. Nested, pre-barrier and variable-step loops remain refused. |
| PlayStation 5 | FAST cyclic PARAM records | The offline record checks the ordered bound reads, guards and both worker modules against one linked reader. It does not prove same-draw pixel identity, launch state, immutable root values, authority or fault-free publication. Keep cyclic programs out of point and v1 selection until those proofs exist. |
| PlayStation 5 | FAST cyclic POS1 records | Detached Wave64 only: POS1.x or .xyzw with exact clip controls, then PARAMs. Other masks, cull, layer routing and no-PARAM loops need separate proofs. Require the actual same-draw pixel link, enabled clip feature and limits, launch state, immutable inputs and fault-free publication before use. |
| PlayStation 5 | FAST cyclic positions only | The detached PRIM.X and POS0 reader has no link words. Require a same-draw pixel shader with no inputs; do not infer one from absent keys. Extended headers still require proof of the opaque context effect. No point or v1 catalog admission, launch, immutable read authority or fault-free publication follows. |
| PlayStation 5 | FAST mixed guard projection | A detached snapshot record rejects the entire guard list if any limit is per-lane. Recording signed limits requires a typed lane source, its entry and retirement proof, and matching worker fault policy. |
| PlayStation 5 | FAST signed lane limits | `Contract::check_turn_guarded` is conditional only. An active 65th turn faults before the body; the group publishes nothing. Prove partition restoration, repeated effects and combined work before allowing partitions. `S_GETPC_B64` still needs independent register control and address authority. No live caller. |
| PlayStation 5 | FAST signed lookahead | Conditional only: a private unit step and VCC comparison may precede the EXEC test, with one mandatory save and intact paired restore in the body. Pretest lane writes, unmatched masks, partitions and register control remain separate stops. |
| PlayStation 5 | FAST unit loops | Only explicit single-phase Wave64 contracts admit disjoint waited scalar-buffer pretests. More than 64 turns faults before publication. No store, implicit LDS, mask rank, plain S_LOAD bound or live launch is admitted by this rule. See the separate private issue rule below. |
| PlayStation 5 | FAST pre-loop issue | `check_unit_store_log` permits one private indexed XYZ site strictly before every guarded loop. Stores inside or after loops need separate occurrence, ordering and retirement proofs. No guest store: prove draw participation, backing disjointness and atomic publication after every worker and raster fault check. |
| PlayStation 5 | Draw resource pressure | Count misses by usage and allocation size on repeated frames. Buffers above 64 MiB or beyond 24 idle entries and 128 MiB can still churn. Measure command pool, framebuffer and pass costs separately before retaining more objects. |
| PlayStation 5 | Retained color input reads | Off by default. Only `RELIFT_ORBIS_VERSIONS=1` at Linux x86-64 player startup opts in (not Android). A current version proves equality of retained contiguous 64 KiB R_X four-byte payload tiles at LOAD, not metadata, whole images or future writes. Normal ordered AGC stores revoke through the inverse mapping; only the owning draw advances its token through its own deltas. Any CPU view, uncertain backing, AMM, pitch gap, VM hook, active capture, debug tracking, shadow or pair observation requires ordered reads. Failed CPU attach rollback permanently disables versions in this VM, even across direct reset. This assumes the stock private backing with no untracked loans or external modification. Other hosts, title eligibility, hardware speedup and console equivalence are unproved. |
| PlayStation 5 | Sampled image input versions | Off by default (`RELIFT_ORBIS_VERSIONS=1`). Only one combined base-level 2D linear or whole-tile 64 KiB R_X/Z_X view, including block footprints, with a matching first spare and resident GPU-read-only direct backing. CPU views, aliases, instrumentation, DCC, mip chains, arrays and multiple samplers reload normally. Measure eligibility on real draws before widening this; no title gain established. |
| PlayStation 5 | Sampled predicate OR | A Wave64 `S_OR_B64` can combine two comparison masks in one unguarded vector run. Across joins, changing EXEC, packed scalar reads or an observed SCC, prove both reaching pairs and all consumers first. Start with `structured/coverage.rs` and `predicate_tests/mask_or.rs`. |
| PlayStation 5 | Clipped color snapshots | Only loaded, unresolved four-byte R_X with saved tiles and 128×128 damage tiles up to 8192×8192. Without a valid swapped-pair mask repair prior damage conservatively. Full readbacks still inspect every visible byte. Measure full-to-clip transitions before attributing frame savings. |
| PlayStation 5 | Comparing retained color tiles during a read | Linux x86-64 except Android, unversioned AGC color reads only. A complete non-AMM direct tile with an existing backing view can compare all 64 KiB under the memory lock without writing equal bytes to scratch. A mismatch preserves the observed bytes and returns to ordinary conversion. This is not a dirty-bit proof: every tile is still read. Split spans, custom readers and missing views keep ordinary copies. Lock contention, hardware cost and gameplay gains remain unmeasured. |
| PlayStation 5 | Mixed and buffered pixel arithmetic | [RDNA 2](https://gpuopen.com/download/rdna2-shader-instruction-set-architecture.pdf) §§3.4, 13.3: keyed DX10_CLAMP for DWORD SDWA multiply with optional NEG1, ADD/MAX and unmodified VOP3 MAD. VOP3 MAD allows one full 32-bit literal word shared by all sources selecting 255. CLAMP follows the separately rounded multiply and add; ABS, NEG and OMOD remain refused with CLAMP. DWORD SDWA SUB, ordered GE, unordered NEQ and CLASS use independently selected vector or scalar sources (RDNA 2 tables 88–89). SUB requires DST_U=0, no CLAMP or OMOD. GE and NEQ compare unmodified sources after input flush. CLASS requires ABS then NEG on SRC0: test the resulting bits, including negative denormals, against bits 0–9 of the unmodified class mask (RDNA 2 §12.9). GE, NEQ and CLASS require implicit VCC with zero SDST, no VCC source or collision with a pending write or saved EXEC. Partial writes, explicit compare destinations, other clamped SDWA controls, modified MAD with CLAMP, and comparisons outside these GE/NEQ/CLASS and plain LT/LE F32 VOPC remain unproved on this route. Consume VCC only through lane-local plain, single raw literal VOP2 or DWORD SDWA CNDMASK after a reaching comparison; no scalar ballot or cross-lane observation. During WQM a scalar left shift by an inline 0–31 into VCC_LO can reuse the pair as an offset: only its low word becomes available, and another select needs a fresh compare. Saved EXEC, pending overlaps, and loads overwriting a defined predicate remain refused. RDNA 2 §12.7 defines CNDMASK as a u32 select with optional FP modifiers; table 88 assigns bit 61 to ABS1. The DWORD ABS1 form clears only the sign of the true operand (IEEE 754 §5.5.1), without numeric conversion or denormal flushing. Console behavior has not been measured. |
| PlayStation 5 | `S_CBRANCH_CDBGSYS` in ordinary launches | Assume no system debugger and `STATUS.COND_DBG_SYS=0`. [AMD RDNA 2](https://gpuopen.com/download/rdna2-shader-instruction-set-architecture.pdf) §3.4 and SOPP 23 specify read-only wave initialization and bit 21, not its GFX10 reset value. AMD's [GFX9 masks](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/amd/include/asic_reg/gc/gc_9_0_sh_mask.h) and [defaults](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/amd/include/asic_reg/gc/gc_9_0_default.h) show separate zero-reset `SPI_CDBG_SYS_*` stage enables. [PAL](https://github.com/GPUOpen-Drivers/pal/blob/dev/src/core/hw/gfxip/gfx9/chip/gfx9_plus_merged_mask.h) gives no SYS enable in ordinary PGM_RSRC; refuse PRIV, DEBUG_MODE and TRAP_PRESENT conservatively. On an authorized console compare entry STATUS[21] and branch-selected output tags in each stage with and without system debugging, recording the launch registers. |
| PlayStation 5 | `V_LOG_F32` and `V_EXP_F32` with FLOAT_MODE 0xc0 and IEEE off | The integer cubics and sparse corrections reproduce gfx1036 and gfx1150 captures, not a measurement of gfx1013. Pixel shaders use the read-only LOG/EXP table ABI 1 (set 1, binding 2); rebuild generated catalogs and runtime together. Compute, geometry and known-answer tests keep the private constant arrays. Repeat the full input sweeps on authorized hardware; do not infer other float modes from these fits. |
| PlayStation 5 | Fragmented attachment reloads | The [projection tests](runtime/guests/orbis/tests/test_fragment_projection.c) check padded R_X and DCC backing identity, not content freshness. Keep eager reads: validate isolation and resident read eligibility under the VM lock, exclude every CPU-visible alias, and revoke on writes or topology changes before testing reuse. |
| PlayStation 5 | Guest range versions | [VM tests](runtime/guests/orbis/tests/test_fragment_cache.c) observe writes only for isolated GPU-only direct pages with resident backing. CPU-visible aliases, AMM, external writers and observers need separate proof. The tracker defaults off; textures, buffers and attachment loads still copy as before. |
| PlayStation 5 | Fragmented image generations | [VM tests](runtime/guests/orbis/tests/test_fragment_cache.c) check revocation on managed writes and topology changes, not GPU image freshness. The test-only caller checks an instant, not a lease. Keep eager reads until observer exclusion, producer writes, resident image ownership and failure ordering are proved. |
| PlayStation 5 | Pixel read versions | Only isolated, GPU-read-only direct spans with one inverse run over whole host pages, under the Linux player observation guards. No live caller. Prove stable session modes, pending writer exclusion and final revalidation before draw replay. |
| PlayStation 5 | Draw range ownership | [Submit witnesses](runtime/guests/orbis/ps_draw_owner.h) cover up to 128 sorted, disjoint GPU-only direct spans with a single inverse each. No CPU-visible aliases, AMM, external writers or transient observer proof. Not a lease: no live caller until complete capture, queue ordering, bounded restart and atomic final publication are proved together. |
| PlayStation 5 | Isolated draw submission | [Fence checks](runtime/guests/orbis/ps_draw_submit.h) allow one fresh start and publish covered color, DCC, depth, stencil and HTILE planes under the final witness lock. PM4 run/submit holds a whole-walk credit across indirect reads, dispatch, draw, DMA/COPY and final observers; even retired read-only walks conflict. Late isolation and all live HLE runs (including descriptors and queued work) stay refused. Video uses VM registration and active-range vetoes. No per-range PM4 exemption, direct non-PM4 or deferred borrower inventory, transient external observer proof or live replay. |
| PlayStation 5 | [PIX1 isolated output](runtime/guests/orbis/pix1_sink.h) | One single-sample, full-mask linear RGBA8 or RGBA16F target selected by draw state, optionally paired with linear D32. Requires a prior exact GPU-only owner witness and resident delta mapping; never allocates a witness or installs a mapping on refusal. No metadata, stencil, aliases, retries, live queue or external borrower proof. |
| PlayStation 5 | External draw access | The [isolated diagnostic](runtime/guests/orbis/ps_external.h) can name intervening transfers, pins, video registrations, mapping and version-mode changes. A quiet interval still refuses: raw borrowers and transient observers lack a sealed lifetime from submission through publication. |
| PlayStation 5 | Direct read and pin history | The [strict isolated fixture](runtime/guests/orbis/tests/ps_external_test.h) checks both serials from arm through publication. Unarmed fixtures, prior retained pointers, private backing access, transient observers and queue identity remain outside this proof. Live repeats stay refused. |
| PlayStation 5 | Checked sampled null branch | [Private compiler fixture](gpus/amdgpu/tests/readcheck_join.rs) combines immutable image bindings, checked reads and color targets. Only one forward Wave64 SCC or uniform VCC exit immediately after exact restore to a terminal null. No varying vote, early coverage exit before a helper-dependent sample, nested null arm or host publication. |
| PlayStation 5 | Compute R32_UINT images | [Opt-in compiler](gpus/amdgpu/src/lower/tx/structured/image_forms/compute_image.rs) only: independent 2D X loads and stores, direct launch T#s, one view per access class, explicit VM/VS drains. No scalar-load producers, branching, wave exchange, LDS, mips or format conversion. Live use needs pinned witnesses, alias and feature checks, private dispatch and atomic publication; no stage or catalog admission. |
| PlayStation 5 | Compute image host checks | [Private witness](runtime/guests/orbis/compute_image_check.c) covers one 2D R32_UINT view per access class, level zero, 4KB_S or 64KB_R_X and isolated GPU-only direct ranges. No live recipe selection, CPU-visible or fragmented mappings, persistent lease, Vulkan creation or atomic publication. |
| PlayStation 5 | Private compute images | [One Vulkan dispatch](runtime/guests/orbis/compute_image_run.h) accepts checked 2D R32_UINT snapshots only. No live selection, mixed buffers, residency or writeback. Before admission prove exact AOT metadata, queue ordering, cancellation and atomic publication under revalidated ownership. |
| PlayStation 5 | Compute image publication | [Isolated tiled output](runtime/guests/orbis/compute_image_publish.h) requires a warm direct backing, immutable metadata and a proved per-item XY store (one group or one invocation per group, no Z repeats). No live queue ownership, catalog selection, arbitrary store transforms or cold backing acquisition. |
| PlayStation 5 | Checked pixel root recipes | [Opt-in v2](gpus/amdgpu/src/lower/tx/structured/readcheck/roots.rs) requires a launch value or one contiguous earlier answer on every path. No signed displacement, ALU/PHI-selected or frozen-prefix source, or live publication. Host-only answers require VM token revalidation; a restart consumes the shared 32-repeat budget. |
| PlayStation 5 | Checked scalar buffers | [Private v2 roots](gpus/amdgpu/src/lower/tx/structured/readcheck/scalarbuffer.rs) require four contiguous launch or earlier payload words, aligned base and offsets, stride 0/1, no swizzle and the full read inside NUM_RECORDS bytes. No partial or zero-filled reads, wider stride, spliced descriptors or live publication. |
| PlayStation 5 | Checked pixel batch v2 | [Grouped reads](gpus/amdgpu/src/lower/tx/structured/readcheck/batch.rs) and the [fenced decoder](runtime/guests/orbis/ps_batch.c) allow 384 direct sites and resident answers. Plain v2 permits more than 32 runs but rejects a dependency chain over 32. A shorter chain permits completion but does not guarantee it: independent runs reached one after another on different paths or restarts can exhaust 32 repeats. Stop with `RL_PS_BATCH_LIMIT` and leave all targets unchanged. Addresses that require an arithmetic result or a selected source, and batch replay in live draws remain unsupported. Joins and non-reads end a run. Checked reads exit once per run (once per site in v1); this bounds read exits, not total driver nesting. Helpers publish nothing and paths without a read need no helper exit. |
| PlayStation 5 | Checked sampler expressions | [Opt-in recipe](gpus/amdgpu/src/lower/tx/structured/sampler_math.rs) only: inline construction or waited words from one fixed checked root, uniform 32-bit operations and paired moves or bit masks. Unrelated checked loads into VCC retain their site ordinals and pending masks. No launch operands, ambiguous joins, pending data or wave-derived bits without the existing zero-quad proof. The [isolated host](runtime/guests/orbis/checked_sampler_bind.h) requires pinned v2 answers and exact image views, with at most 128 static image slots. No compiler join from computed samplers to the checked image table or live replay; untraced sources remain unsupported. |
| PlayStation 5 | Checked image replay | [Opt-in image compiler](gpus/amdgpu/src/lower/tx/structured/checkedimage.rs) requires immutable launch or unconditional frozen descriptors and uniform scalar participation. No live draw binding. Checked descriptor words need host-verified provenance, typed demand binding, pinned backing and private retries. Divergent retirement and helper-only requests remain unproved. |
| PlayStation 5 | Checked descriptor demand | [Opt-in compiler](gpus/amdgpu/src/lower/tx/structured/readcheck/checkeddesc.rs) requires one waited contiguous checked read per image and plain sampler slice, immutable single-root addresses and uniform scalar control. Image and sampler registers may be reused outside each reaching interval. A reaching image edit, partial plain load, unequal join or lane-dependent description still stops. The opt-in stage pairs computed sampler uses with checked callbacks, but not v2 answers or host activation. No live host: typed demand uploads, version pins, device limits and private retry/commit are still required. |
| PlayStation 5 | Checked descriptor groups | [Grouped checks](gpus/amdgpu/src/lower/tx/structured/readcheck/checkeddesc.rs) retain one missing description per attempt. More than 32 missing descriptions still reach the repeat limit. Separated uses and on-demand buffer accesses still cost one exit each. |
| PlayStation 5 | Checked image retirement | [Private color-only attempts](gpus/amdgpu/src/lower/tx/structured/checkedimage/earlyend.rs) can retire at a full-width EXEC clear and terminal disabled MRT0 VM DONE with no interior entry. RDNA 2 §11.1 lists compressed EN=0 but Table 106 restricts zero to NULL. Either COMPR value here models a color-only kill, not hardware legality for MRT0. A bare null behind a scalar branch is killed here even though hardware would keep pixels still in EXEC valid. The host must refuse checked draws with depth, stencil or coverage-dependent state until that distinction is implemented. No mixed reductions or new reads after a coverage exit. |
| PlayStation 5 | Checked color exports | [Compiler only](gpus/amdgpu/src/lower/tx/structured/readcheck/export.rs): dense 32_R, FP16 RG/RGBA and 32_ABGR colors with one mask per target across paths, terminal null or code after color. No depth, stencil, sample mask, disabled color with unproved retirement, or conflicting partial export paths. Before MRT replay, snapshot, reset, revalidate and commit every attachment together; the private host fixture commits only one. |
| PlayStation 5 | Checked scalar pixel build | [Opt-in compiler](gpus/amdgpu/src/lower/tx/structured/readcheck.rs) only: one immutable launch pointer, aligned immediate spans, scalar control, ordinary SGPR expressions with defined SCC and optional leading position discard. No default catalog or draw binding. Width-matched EXEC saves and exact restores permit peer-free WQM; no exports while expanded. Dependent addresses, V# descriptors, other coverage and helper-dependent operations still need proof. |
| PlayStation 5 | Checked pixel Vulkan attempt | [Private attempt](runtime/guests/orbis/draw_checked.h) only: one trusted v1 scalar site, auto triangle, full viewport, tight RGBA8 CB0 and no guest window. The exact image limits include the tight RGBA8 size; driver padding is checked after image creation, before memory allocation. No live catalog entry, request resolution, replay or guest write. Multiple sites, sampled inputs, depth, blending and MRT need separate plans. |
| PlayStation 5 | Compute tiled image transfers | [Private level copies](runtime/guests/orbis/surface_gfx10.h) cover one thin, uncompressed 2D 4KB_S or 64KB_R_X level, not shader admission or guest publication. Prove mip tails, arrays, thick 3D, MSAA, DCC and HTILE separately, then check pinned descriptor identity, aliasing and atomic writeback before enabling dispatch. |
| PlayStation 5 | Checked VCC scalar data | [Arithmetic addresses](gpus/amdgpu/tests/readcheck_math.rs) can combine separately proved words. A scalar ALU write or completed scalar load replaces only its own words. Nine Wave64 cases on RDNA 2 gfx1036 (not a PS5) cover S_MOV_B32, S_ADD_U32 and ordinary and buffer loads. Wave64 mask writes still invalidate both words; the older roots route also invalidates the sibling on partial writes. Wave32 high is separate data. No mask authority from scalar data, M0, trap temporaries, EXEC, GLC/DLC, negative or unaligned immediates, or live draw binding. |
| PlayStation 5 | PIX1 scalar read data | [VCC words](gpus/amdgpu/tests/pixsmem.rs) may carry scalar load data, pointers, descriptors and offsets after LGKM completion. One complete retained grant must cover each issue. Wave64 partial writes discard the other word as evidence. Scalar data never supplies predicate, branch or coverage authority. No new VMEM operands, helper, coherent memory or host publication proof. |
| PlayStation 5 | Checked address lane storage | [Arithmetic origin proof](gpus/amdgpu/src/lower/tx/structured/readcheck/roots/math/parked.rs) follows a private VGPR slot with an in-range inline index and one scalar expression on every reaching path. Other reads and writes to other VGPRs cannot replace it. Refuse dynamic or wrapped selectors for the selected read or writes to that VGPR, ordinary vector aliases, missing or conflicting writes and loop-carried replacements. No first-active inference or direct VCC lane input. Emission still needs separate lane projection, completion and coverage checks. |
| PlayStation 5 | Checked pointer clobbers | [Pointer tracing](gpus/amdgpu/src/lower/tx/structured/readcheck/roots.rs) tracks mask and first-lane destinations without proving their values. Neither supplies pointer authority. Unproved EXEC restores, non-EXEC WQM and image peers still stop the checked build; no new descriptor or draw support. |
| PlayStation 5 | Checked first lane | [Private attempts](gpus/amdgpu/src/lower/tx/structured/facts/firstlane.rs) copy a VOP1 source locally only after full-EXEC moves or uniform VCC selects of proved scalar bits on every incoming path. Refuse varying or undefined words, reduced or expanded EXEC, primitive-flat inputs, vector loads and distinct-key loops. Prove equal addresses, immutable contents and helper coverage separately before extending this. No ordinary catalog or draw change. |
| PlayStation 5 | Checked MIMG views | [Private requests](runtime/guests/orbis/ps_desc_image.h) use frozen opcode, dimension and channels, not shader-supplied type claims. The material route requires single levels except cube and LOD query, equal filters for clamp or gather, identity RGBA8 for fetch and size, and no anisotropy. Specialized layered/indexed recipes require independent launch evidence. No writes, atomics, speculative uploads or live binding. |
| PlayStation 5 | Checked image records | The [private owner](runtime/guests/orbis/ps_desc_image.h) prepares ordinary typed image and sampler recipes from immutable demands. Unnormalized sampling, unproved mip/anisotropy semantics and unsupported DCC remain stops. Before enabling kind 2, freeze operation metadata, exclude writers and aliases, pin backing and actual Vulkan resources through each fence, bind inert slots and revalidate terminal state before publication. No live caller. |
| PlayStation 5 | Checked pixel wave tests | [Private attempts](gpus/amdgpu/src/lower/tx/structured/facts/forkcover.rs) also admit peer-free forward EXECZ and immediately narrowed VCCZ arms with fresh waited scalar reads and exact restore. Groundwork only: none of the 1,617 measured image shaders qualify. No images, WQM, other varying votes around reads, scalar escape, nested control or loops in this extension. Unproved SCC and packed predicates as lane bits remain refused. |
| PlayStation 5 | Checked pixel catalog | The off-by-default `relift-orbis-stage/checked-pixel-rows` build feature retains unsampled v1 sites or larger v2 tables (34–384 sites) only after ordinary lowering fails. Selection validates the table and stops with `checked pixel not supported yet`. Frozen image/sampler metadata needs a new version; no draw execution or live refill is enabled. |
| PlayStation 5 | Checked vector pixel buffers | [Explicit compiler only](gpus/amdgpu/src/lower/tx/structured/readcheck/buffers.rs): at most 16 straight-line frozen V# uses, launch or waited contiguous direct payload. No conditional or cyclic freeze, split/computed descriptor, descriptor retry, dynamic formatted field, D16, swizzle, writes or atomics. A caller must prove and bind the full immutable readable ranges at 134; no catalog or runtime activation. |
| PlayStation 5 | Checked pixel quad reads | [Private replay](gpus/amdgpu/src/lower/tx/structured/checkedimage/quad.rs) admits whole-quad MOV, ADD and SUB only. Row shifts require a guest wave layout proof. Cutoff, divergent retirement and lane-dependent misses need a helper participation proof before retry. No live binding. |
| PlayStation 5 | Checked late pixel buffers | [On-demand compiler only](gpus/amdgpu/src/lower/tx/structured/readcheck/late.rs): a unique launch or waited direct V# on every incoming path, including bounded revisits. No changing, split or dependent descriptors or mixed GLOBAL loads. No host descriptor validation, executed-use uploads, retries or catalog activation for this protocol. |
| PlayStation 5 | One checked scalar answer | The [isolated host service](runtime/guests/orbis/ps_answer.h) accepts one matched v1 launch-pair site. It does not prove live queue ownership, handle grouped or derived demands, submit attempts, restart or publish. A caller must freeze launch state and exclusions and recheck every witness under the publication lock. |
| PlayStation 5 | Checked pixel shader reads | The [private refill tests](runtime/guests/orbis/tests/test_compute_pages.c) cover host-recomputed scalar spans in isolated fixtures only. Roots and nonnegative byte deltas are frozen at launch or come from one contiguous earlier payload each. Only aligned 48-bit pairs and unswizzled scalar buffers with stride 0/1 and full in-range words are supported. Wider strides, partial loads, varying visits and general address arithmetic need separate proofs. Live writers and target ownership are unproved and refused. The inline 4×4 RGBA8 fixture can commit after locked input and target checks. The fixture unlocks for waits and reloads private state on one fresh epoch within 32 repeats. No draw caller, GPU bindings, descriptor service or live replay. Prove external writer exclusion, cancellation, issue and stage checks before activation. |
| PlayStation 5 | [Frozen draw inputs](runtime/guests/orbis/ps_inputs.h) | [Isolated catalog draws](runtime/guests/orbis/draw_input.c) keep at most 1 MiB and 1,024 exact observations per epoch, including launch validity, textures, target seeds and metadata. Oversize views, repeated shader probes that overlap, storage and atomic outputs stop. Requires fixed mappings and draw state; returns only private host color zero. Same-kind overlaps, subrange lookups and missing reads stop. No live draw capture, atomic snapshot, mapping or write authority. Shader-only addresses in CPU-writable memory still need writer exclusion before first touch. |
| PlayStation 5 | Linear color sets | [Byte transfers](runtime/guests/orbis/color_set.h) cover unswapped, non-sRGB RGBA8, R8, RG8, R32F, RG16F, RGBA16F and RGBA32F. Packed and other formats, tiling, compression, extra layers and blending are refused. No draw caller. |
| PlayStation 5 | Repeated color publication | [Isolated fixtures](runtime/guests/orbis/tests/ps_colors_test.h) only. After a repeat, one to eight dense linear slots with matching export masks can commit together on Linux x86-64. Each needs one GPU-only direct run and no overlapping backing or observers. No depth, live ownership proof, GPU submission or fence integration. |
| PlayStation 5 | Checked private pixel memory | Opt-in only. ADDTID needs a dominating zero M0, disjoint whole-wave slots, a write on every path, exact coverage, immediate LGKM drains and externally guaranteed private LDS. GLOBAL needs an immutable USER pair, copied directly or with a constant vector byte delta; no late pointers, varying addresses, negative displacements or cache modifiers. X3 uses two exact requests. Live draw activation remains blocked on ownership and launch validation. |
| PlayStation 5 | Fragmented image observers | The [locked mapping walk](runtime/guests/orbis/tests/test_fragment_facts.c) covers whole effective host pages for color, DCC and aliases. An existing direct read view does not exclude external observers. The [VideoOut mirror](runtime/guests/orbis/tests/test_video_ranges.c) covers registered, queued and presenting VAs, including close and reopen. Delayed copyout and transient observer changes still need independent lifetime proofs. No draw skips its input read. |
| PlayStation 5 | Checked buffer records | [Private packer](runtime/guests/orbis/ps_bufhost.h) only: 16 uses, contiguous validated V# words, raw OOB3 or aligned fixed-field OOB0/1. No guest reads, VM authorization, mixed image records, live draw or replay. An owner must validate and pin exact immutable spans, reset on version changes and enforce fenced request and commit order. |
| PlayStation 5 | Dense typed compute grids | Only a single indexed `BUFFER_STORE_FORMAT_XYZW` with a proven unmodified `group.x * 64 + lane.x` shift-add, plain moves, one Wave64 per X group and a complete guarded window may run in parallel. Limit X to `ceil(NUM_RECORDS / 64)` only when the uploaded V# count matches the bound count; zero records still fail binding. Other index expressions, repeated Y/Z rows, overflowing products, count mismatches and partial windows keep ordered dispatch. Prove disjoint access and first-fault equivalence before widening. |

| PlayStation 5 | Straight-line constant Z sampler snapshots (`0x402`, color `0x14`) with `V_EXP_F32` or `V_LOG_F32` | Only plain VOP1 on a ready VGPR, wave64, FLOAT_MODE 0xc0, IEEE off. Neither instruction has a clamp modifier; both DX10_CLAMP states remain keyed. Verify other sources, SDWA sign and subword controls, DPP lane routing, VOP3 modifiers and other modes separately before admitting them. |
| PlayStation 5 | `V_RSQ_F32` in wave64 constant Z pixel snapshots, guarded compute and NGG | Plain VOP1, ready VGPR, FLOAT_MODE 0xc0 and IEEE off. Pixel table ABI 2 appends the existing RSQ words to the unchanged ABI 1 LOG/EXP prefix at set 1, binding 2. The shared reciprocal-square-root table comes from gfx1036 measurements. Bit equality on PS5 silicon is still an assumption. Repeat both exponent-parity sweeps and special-value cases with authored console compute and pixel fixtures. |
| PlayStation 5 | `V_COS_F32` wave64 compute, plain VOP1, VGPR source | The exact table models gfx1036, not measured PS5 silicon. Compare the public authored capture against PS5 and leave other launch modes and modified encodings unsupported. |
| PlayStation 5 | Graphics `V_SIN_F32` and `V_COS_F32` | [RDNA 2 ISA §12.8, pp. 142–143](https://gpuopen.com/download/rdna2-shader-instruction-set-architecture.pdf) defines turns (2π per unit), denormal support and examples including maximum finite magnitude, not the exact polynomial or a narrower finite input interval. Plain VGPR VOP1 in admitted sampled pixel and lane-local NGG arithmetic, FLOAT_MODE 0xc0, IEEE off. Exhaustive gfx1036 wave64; wave32 agrees on 64 vectors and 16 full sign/exponent rows, not measured exhaustively. Both are inferences for PS5, not console results. Refuse modified encodings, other modes, and unproved control flow, register and resource effects. No driver-trig fallback if set 1 binding 2 cannot be allocated or verified. |
| PlayStation 5 | `V_SQRT_F32` wave64 VGPR and SDWA NEG ×2, `V_LOG_F32` SDWA NEG | The square-root coefficients and both modifier checks come from gfx1036 wave64 with FLOAT_MODE 0xc0 and IEEE off, not PS5 silicon. Repeat both mantissa sweeps and signed special values on console. |
| PlayStation 5 | Opt-in ordinary Wave64 compute math | Plain VGPR RSQ/SQRT/SIN/COS reuse gfx1036 c0, IEEE-off results, not console captures. Require graphics math ABI 3 except for SQRT. SDWA MUL modifiers follow gfx1036 normalized rounding; confirm underflow and signed zero on console. No geometry launch follows from this. |
| PlayStation 5 | Wave64 FP32 output controls | Only checked c0, IEEE off, DX10 on. FRACT, RCP, EXP, LOG and SQRT output modifiers use full DWORD SDWA or VOP3 controls. DPP, partial outputs and unverified source forms stay out. Confirm signed zero and near-normal scaling on the console. |
| PlayStation 5 | Wave64 accumulators | MAC reads both halves of VDST, rounds separately and scales before clamp. The 287/321 rules are inferred from RDNA, not measured on PS5 or gfx1036. Clamped or scaled FMAC needs a separate fused underflow proof. Keep the active-lane NaN stop for scaled arithmetic without proven payloads. |
| PlayStation 5 | Checked Wave64 value forms | Test signed and short saturation, half selection, FREXP, interpolation offsets, cube ties and normalized packing on console. This does not admit new overlapping compare masks, cross-lane operations, division helpers, LDS interpolation or unverified compact half siblings. |
| PlayStation 5 | FAST signed normalized pairs | Only plain two-source PS5 VOP3 in the checked Wave64 body and its access observer. Recheck exact rounding on console; the raw register result is not a compressed pixel export. |
| PlayStation 5 | Wave64 ternary FP32 clamp | Checked c0, IEEE off, DX10 on: VOP3 MAD, FMA, MIN3, MAX3 and MED3 scale before saturation. Confirm signed zero, underflow and PS5-only split MAD on console. The host must preserve fused FMA and separate MAD rounding. |
| PlayStation 5 | Discard snapshot `IMAGE_GET_LOD` behind `S_CBRANCH_VCCZ` | Only the first branch may use a uniform `V_CMP_GT_F32` writing VCC: VOPC or VOP3 (including literal forms), or unmodified full-DWORD SDWA. Both operands must be scalar values or proven scalar splats. Per-lane conditions stay refused: a local predicate cannot replace the guest wave vote. Check both query and skip paths with partial coverage and distinct lane predicates before widening this proof. |
| PlayStation 5 | Clamped subtraction after a guarded LOD query | Only a waited, single-component clamped query followed by full-DWORD SDWA `V_SUB_F32` with inline left operand, CLAMP and no other modifiers is proved. The subtraction destination must already be defined on the skip path. Test in-place and separate destinations through a post-join consumer before extending this form. |
| PlayStation 5 | Discard snapshot after an empty-wave exit | A scalar load after `S_CBRANCH_EXECZ` to the null export is refused: the CPU snapshot would read it even when no lane survives. Loads before that exit, temporary EXECZ regions and image operations using already loaded descriptors retain their existing checks. |
| PlayStation 5 | In-place saved-mask SCC0 exit | After Wave64 `S_ANDN2_B64` updates the saved mask in place, Relift can read scalar data before the draw without knowing whether any wave survives. In VCC integer chains only a buffer descriptor read from an already known address may supply a new dependency after the exit. Relift rejects a pointer, offset, image or sampler loaded after the exit in those chains. |
| PlayStation 5 | Sampled pixel discard exits | Saved coverage can only shrink. Before retirement, ordinary joins and loops keep their independent proofs; branches entering an exit past its witness, further control after retirement and post-exit guest reads stop. An empty exact EXEC can end directly. Otherwise require a verified null block or an explicit EXEC clear. A continuing arm, an export with data or a store is not a discard endpoint. No subgroup vote or early helper kill. |
| PlayStation 5 | Separate survivor mask | A Wave64 `S_ANDN2_B64` writing a different pair before an SCC0 null exit cannot guard a later scalar snapshot load. An image using descriptors already available before the exit still has its usual proof. |
| PlayStation 5 | Discard snapshot indirect VCC address | Only a pre-branch `S_LOAD_DWORDX2` into s[106:107] immediately followed by a full LGKM wait may supply the frozen pair. A separate `S_BUFFER_LOAD_DWORD` to s106 may supply scalar data after a full wait. Neither load establishes a projected wave predicate. A wave-width EXEC save may reuse aligned entry SGPRs because it invalidates their snapshot sources. Pending reads or overwrites, saved coverage aliases and stale roots remain refused. |
| PlayStation 5 | Wave64 MRTZ retirement | Only the straight, waited scalar snapshot with a final plain `V_CMP_LT_F32` to VCC, EXEC minus VCC, SCC0 to cleared EXEC and an empty MRTZ exit can return untouched window Z on survivors. Both exports require DONE and VM; no image, helper, extra branch, post-compare scalar consumer or arithmetic depth. VCC_LO and VCC_HI source overlap with the final ENC_VOPC compare matched an ordinary scalar on gfx1036 for full and partial EXEC, not on PS5 silicon. AMD RDNA 2 §6.2.4 calls first-pass overlap unpredictable. Other encodings, Wave32 and compute do not inherit this rule. |
| PlayStation 5 | Sampled depth arithmetic | Plain FP32 min/max reductions and products can carry a unit-depth proof. Every sampled bound requires the same draw-time UNORM checks on all bound views. Partial writes, unproved modifiers, unbounded arms of conditional selects and reciprocals with unknown denominators remain refused. No implicit depth clamp. |

| PlayStation 5 | Discard snapshot comparison masks | Wave64 `S_AND_B64` can combine aligned compare masks and earlier intersections. Neither half may overlap a pending scalar load. A partial write or conditional redefinition invalidates the pair. These masks have no frozen scalar identity: they cannot supply an address, index, descriptor or scalar data. This does not extend the uniform read guards below to lane-dependent loads. Guarded quad `S_LSHL_B32` of a loaded word before the branch remains outside the descriptor-offset proof; a scalar write to VCC cannot stand in for a comparison mask. |
| PlayStation 5 | Snapshot VCC integer words | Only waited, uniform in-place buffer-word ADD or shift and an AND of the ADD result with inline integer operands are proved. The result is scalar data, not a lane mask or descriptor. Existing indexed-load proofs and the saved-exit read caveat still apply. |
| PlayStation 5 | Discard snapshot packed interpolation with outstanding scalar reads | Only the existing VOP3 P1LL/P2 center forms with VGPR barycentrics, no scalar addend and the proved primitive mask may cross unrelated scalar loads. They do not retire any pending scalar word. |
| PlayStation 5 | Last-use interpolation alias | Sampled V_INTERP_P1_F32 may overwrite its last I source under the RDNA2 32-bank LDS model. This is not a console measurement of the custom chip's HALF_LDS state or rounding. A later read of overwritten I or J, incomplete pair, lost primitive input or partial execution still stops. |
| PlayStation 5 | Scalar-only pixel materials | With user SGPRs, empty image bindings require a nonempty proven load schedule and no MIMG operations. Exact entry coverage suffices for ordinary arithmetic, not derivative or lane operations. Scalar-only discard, image stores and unknown helper provenance need their own proofs. |
| PlayStation 5 | Structured material launch | Validate the input link independently from each image view. Wave32 still excludes non-2D, comparison, query and samplerless bindings, plus shifted clamp or gather. Wave64 does not prove raw W, front face, entirely flat inputs or packed parameters beyond PARAM15. |
| PlayStation 5 | Structured discard bindings | Frozen unguarded samples need a proved survivor mask and late kill. Draw-path predicates cannot be substituted for discard predicates; combining the two needs separate load and sample guards. Guarded image sites remain ordinary 2D only. |
| PlayStation 5 | Structured image views | No 1D arrays or multisampled images. 1D requires implicit FP32 point sampling; cube requires explicit FP32 level or LZ with normalized nonseamless point sampling. Array and 3D views require one level; 3D requires linear storage. Compare and LOD query are 2D only. Generic samplerless fetch needs an identity RGBA8 view and level zero. |
| PlayStation 5 | Pixel launch without user SGPRs | Resource-free arithmetic uses a linked center-only launch, dense FP32 parameters, no quad or retirement and a single full color export. No SMEM, image descriptor or fabricated user slot is supplied. Nonuniform Wave32 forward branches and unsupported barycentric control still need independent proofs. |
| PlayStation 5 | Negated VOP3 MAC in sampled arithmetic | A clamped FP32 MAC may negate either or both explicit inputs with known DX10 clamp, flushed non-IEEE FP32 and no scale. ABS, OP_SEL, accumulator modifiers, an encoded third input, and scale combined with NEG or CLAMP remain outside this proof. |
| PlayStation 5 | Structured sampled pixel waits | VM reads and overwrites require completion on every CFG path. Out-of-order scalar returns still require LGKM zero; dynamic SGPR wait thresholds, stores, GDS and nonterminal export sequences need separate proofs. Descriptor-arm cloning and snapshot provenance can still refuse otherwise safe schedules. |
| PlayStation 5 | Discard snapshot sample with outstanding scalar reads | `IMAGE_SAMPLE` must have all eight image and four sampler words ready. Other pending scalar destinations stay unavailable until a full LGKM wait. The VM wait for results is independent. |
| PlayStation 5 | Discard snapshot sampler OR while loads are pending | Only the existing fourth-word OR with inline zero may overlap an unrelated scalar load. Both the source and the destination must be clear of pending writes. The descriptor provenance and literal checks still apply. |
| PlayStation 5 | Discard snapshot primitive mask | M0 must copy the untouched primitive input before interpolation or a branch. A straight-line prefix may issue scalar loads, waits, MOV, WQM, ADD, LSHL, AND or OR only with disjoint destinations and the usual dataflow and wait proofs. A duplicate write or an overlapping load, even if waited, still stops. |
| PlayStation 5 | Uniform discard snapshot `VCCZ` / `VCCNZ` read guards | Wave64 before coverage reduction: a full-word SDWA F32 compare of two scalar or inline operands, or the `S_AND_B64` of two such ballots in the same straight-line block. Draw-time comparisons use the earlier frozen source versions and flush F32 subnormals. At most two nested load tests; guarded images need matching descriptor and sampler guards. A single `S_MOV_B64` may copy the result. A waited `S_LOAD_DWORD` or register `S_MOV_B32` may supply VCC_LO as data. The overlapping `V_CMP_EQ_F32` reads old VCC_LO in both halves only for src0=VCC_LO, src1=ordinary SGPR, implicit VCC destination, no modifiers, c0 and IEEE off. Measured in a compute shader on RDNA2 graphics hardware (gfx1036), not on a PS5. A uniform comparison does not prove that a wave survived an earlier coverage exit. Relift refuses these guards after coverage reduction or across a join. Crossing branches, varying ballots, partial masks and high-half aliases still stop. Neither `S_BITCMP1_B32` nor an unproved `S_CSELECT_B64` mask can replace the ballot. |
| PlayStation 5 | Guarded discard snapshots | A guarded 2D slot requires the image and any loaded sampler words under the same frozen test sequence. On a skipped arm no descriptor is read; Vulkan gets a typed zero image the shader never reaches. Partial, mixed or malformed slots fail by name. A forward SCC if/else with straight-line arms uses opposite tests of the same user or waited word and keeps only definitions valid on both paths. A later SCC consumer requires a fresh definition after the join. Nested alternatives, other crossing branches and unrepresentable read guards remain unsupported. Compare both arms and skipped reads on console. |
| PlayStation 5 | Draw-uniform pixel read paths | The forward Wave64 route can short-circuit frozen scalar tests before loads and ordinary 2D image slots, including unrelated sampler and image load depths. Region, word and binding limits still apply. An unknown wave vote cannot guard a CPU read: no guest-wave reachability witness or transactional replay exists. |
| PlayStation 5 | Computed sampler descriptors | Only draw-uniform, ready scalar words on acyclic nonterminal paths can supply a computed sampler. Pointer roots still require one unmodified frozen span. Mask-derived words, unequal reaching versions at a join, unavailable dependencies and unsupported sampler bits remain refusals. |
| PlayStation 5 | Split pixel image descriptors | The structured route can bind a fixed image per site from eight waited scalar versions, evaluated only on an active draw path. Pending or mask-derived words, unequal joins, scalar writes to those registers after loop entry or control, and terminal projection remain refused. Loop loads still require invariant addresses. The ordinary texture decoder rejects unsupported views and bits. |
| PlayStation 5 | Branch-selected descriptors | A differing descriptor version needs a separate arm-local slot. A join can split a single-entry run of immediately waited samples across its two incoming arms. Shared targets, partial spans, pending words, intervening effects and unsupported sample types still need a proof. Compare both arms and poisoned skipped descriptors on hardware. |
| PlayStation 5 | Discard with plain 2D `IMAGE_LOAD` | The [RDNA 2 guide](https://docs.amd.com/v/u/en-US/rdna2-shader-instruction-set-architecture), §§8.2, 9.6 and 12.16, specifies unsigned texel coordinates and zero for bad texture reads, but does not explicitly define PS5 texel-coordinate overflow. Its field table asks for `UNRM=1`, while observed PS5 `IMAGE_LOAD` encodings clear the bit. Confirm unsigned coordinates and all four channels on an authored console fixture with both bit values, a full RGBA8 identity view, each edge, coordinates of -1, and very large coordinates. Host fixtures test Relift’s explicit bounds check, not PS5 silicon. |
| PlayStation 5 | `sys_pipe2` (687) under pressure | Measure the initial buffer capacity in each direction; whether and when the buffer grows and its resulting capacity; and how much free space makes `poll` and `select` report a descriptor writable. Public FreeBSD sources do not establish these PS5 measurements. |
| PlayStation 4 and 5 | `sys_socketpair` (135) local stream pressure | Measure default send/receive limits in each direction and the writable readiness threshold as readers drain the queue. Public FreeBSD sources do not establish the console limits. |

---

## 1. Guests

### Switch (`switch`)

#### Missing system services (medium each)

- Missing: the service manager has no factory for `audin:u` (microphone), `nfc:*`, `caps:*` (album and screenshots), `sfdnsres` (DNS), `pdm:*` (play statistics), `btm:*` (Bluetooth management) or `ngc` (word filter). `nfp:user` and `ldn:u` are separate services. An unregistered name is reported and returns `SM_RESULT_NOT_REGISTERED`.
- Why: programs that need these services cannot use them. Where the console can report an absent device or an empty result, start with that behavior.
- Where: `runtime/guests/switch/services.c`, `runtime/guests/switch/sm.c` and `runtime/guests/switch/srv_*.c`.
- Read first: Switchbrew's pages for the service and the program's handling of its results. Start `pdm:*` with a measured query and reply; play statistics are not the same as the `prepo:*` report sink.
- Verify: IPC tests through `rl_svc`, including service opening, reply sizes and absent-device results; `make -C runtime test`.

#### Motion input (medium)

- Missing: HID keeps several fusion and accelerometer settings, but the six-axis start and stop calls are stubs. There is no motion port or path from host samples to the guest's shared-memory sensor buffers. Rumble is separate and works.
- Why: a program that reads a gyroscope or accelerometer cannot get live samples.
- Where: `core/input/src/native.rs`, `runtime/guests/switch/hid_priv.h`, `runtime/guests/switch/srv_hid*.c`, `runtime/host/window_sdl3.c`.
- Read first: Switchbrew's HID shared-memory and six-axis pages and SDL3's gamepad sensor API.
- Verify: feed scripted samples at known times and check both the samples and counters read from HID shared memory before start, while active and after stop.

#### Thread suspend (small)

- Missing: SVC `0x32` (`SetThreadActivity`) falls through to the unknown-SVC handler. A program cannot pause and resume another thread through the guest kernel.
- Why: A program that pauses a worker cannot control when it becomes runnable again.
- Where: `runtime/guests/switch/svc.c`, `runtime/guests/switch/ksched.c` and the kernel thread state.
- Read first: Switchbrew's SVC entry and the scheduler's runnable and wait states.
- Verify: an SVC test pauses another thread before and during a wait and shows it only runs after resume. Check invalid handles and activity values too.

#### Runtime loading of NRO modules (medium)

- Done: `ldr:ro` and `ro:1` register NRR records and map, relocate and unload NROs that the build lifted ahead of time. The build lifts every NRO a romfs NRR lists as its own module and treats the program as closed only when all of them are lifted. An unlisted or unbuilt module stops with its SHA-256 and is never interpreted. Tests: `relift/tests/e2e_ldrro.rs` (register, two loads, a callback through relocations, unload), `runtime/guests/switch/tests/test_loader.c` and `test_srv_ldrro.c`. The synthetic test does not establish compatibility with every module set.
- Missing: coverage outside the synthetic fixture is incomplete. A session holds at most 64 records and 64 mapped modules. `ro:1` shares `ldr:ro`'s table and has no behavior of its own.
- Why: a program that loads a module the synthetic fixture does not cover (several NRRs, many modules mapped at once, a module that imports another module's symbols) can still fail at run time.
- Where: `runtime/guests/switch/srv_ldrro.c`, `runtime/guests/switch/loader.c`, `relift/src/switch/closed.rs`, `guests/switch/formats/src/nrr.rs`.
- Read first: Switchbrew's RO service page and the `nn::ro` calls the program makes; the `ldr:ro` log lines name each module loaded and unloaded with its address.
- Verify: run a program that loads, calls and unloads several listed modules, and check the log lines and results; extend `e2e_ldrro.rs` with more than one NRR and a module that resolves a symbol from another loaded module.

#### Open fallback for the extension font (small)

- Missing: `pl:u` loads the player's system font first, then packaged fallback data. Without either for the `Nintendo extension` slot, it reports the missing font by name and returns not supported. The shipped fallback set does not include this slot.
- Why: a program that needs those glyphs cannot display them from the fallback alone.
- Where: `runtime/guests/switch/srv_pl.c`, `relift/src/switch/fonts.rs`.
- Read first: the fallback font licenses and coverage of the requested code points. Do not ship a system font.
- Verify: run without imported fonts; check the font type, glyph coverage and IPC readback. Confirm a player-supplied font still takes precedence.

#### Texture comparison on copied objects (small, check first)

- Missing: the NVN1 replacement compares descriptors found by object address; a copied object without a registered descriptor stops with "not a texture". NVN2 keeps the driver's own comparison. Check that copying the object is supported before changing NVN1.
- Why: Only a supported copy should produce the same comparison as the console.
- Where: `runtime/guests/switch/nvn/nvn_tex.c` (`nvnh_nvnTextureCompare`, `tex_of`).
- Read first: the driver's comparison and the texture registration rules.
- Verify: compare an initialized texture against itself, a copy and a distinct texture; compare the results with hardware.

#### Constant-bank loads across the bound size (needs console measurement)

- `gpus/sm86/tests/bank_bounds.rs` pins relift's indexed `LDC.64`: at byte 8 with 12 bytes bound, it keeps the first word and zeros the second. Aligned fixed offsets omit the size check (`gpus/nv/src/translate/mod.rs:1020-1041`).
- The copy path pads with zeros to 64 KiB; the direct path binds the exact capped range, so a read past it is governed by the host driver's Vulkan robustness behavior (`runtime/guests/switch/nvn/nvn_draw.c:2000-2013,2179-2187`).
- On Switch, record the sizes accepted or rounded and compare `LDC` with `RZ`, direct constant-bank `MOV`, and register-indexed loads inside and past the effective bound. Use distinct nonzero sentinels and record both words of a genuinely split `LDC.64`; a rounded-up bound is not a split.
- Mesa `d31140da86c68e665afb20119f9248beab56c65b` (MIT): `src/nouveau/compiler/nak/from_nir.rs:3592-3623` and `lower_copy_swap.rs:39-55` show direct copies and indexed loads; `src/nouveau/vulkan/nvk_cmd_draw.c:4387-4405` and `nvk_physical_device.h:62-66` show binding alignment, not the hardware result.
- envytools `f102b82381f3f11cee113d16374c87091db039d9` (MIT): `envydis/gm107.c:301-311,524-539,1889,2073` describes encodings, not out-of-bounds results.
- NVIDIA open-gpu-doc `9fdf5c4062007929d9f4e6cbad9c9771fe61b880` (MIT): `classes/3d/clb197.h:4067-4074,4094-4098` defines size, address and slot validity, not what the load returns.

#### Shader end detection (small, check first)

- Missing: `nvnProgramSetShaders` stops if it cannot find the end of a stage. A bad pool address and a valid shader the scan cannot end need separate checks. Check which case can occur with a valid input.
- Why: A valid shader should not stop at setup, and a bad pointer should not be mistaken for a scan error.
- Where: `runtime/guests/switch/nvn/nvn_prog.c` (`set_stages`) and `runtime/guests/switch/nvn/nvn_shader.c`.
- Read first: stage GPU-address translation and `nvn_shader_note`.
- Verify: capture the stage address and mapped range at a reproducible stop. Add a test for the actual failure and keep a named stop for malformed shaders.

#### Picture in the top-left of a larger surface (small, check first)

- Missing: the presenter scales to a destination rectangle. Test whether it fills a larger surface when a program renders a smaller picture and requests a full-surface destination.
- Why: A correct guest image can still occupy the wrong part of the window.
- Where: `runtime/guests/switch/srv_vi.c`, `runtime/guests/switch/nvn`, `runtime/core/present.c`.
- Read first: VI's reported dimensions and the source crop and destination rectangle handed to the presenter.
- Verify: reproduce in both console modes; log both rectangles and add a test for the stage passing the wrong dimensions.

#### 32-bit address spaces (large)

- Missing: `runtime/guests/switch/kmem.c` rejects the 32-bit address-space types at process start. The Switch frontend also uses AArch64 code and relocations; enabling an address-space type alone would not run AArch32 code.
- Why: a 32-bit executable cannot run.
- Where: `runtime/guests/switch/kmem.c`, `runtime/guests/switch/loader.c`, `guests/switch/guest/src/program.rs`, `cpus/arm32`.
- Read first: Switchbrew on process address-space types and the Cortex-A57's AArch32 instruction set.
- Verify: build and start a synthetic 32-bit NSO; check its address layout, relocations and SVC returns. Check new instruction forms with `relift-check`.

#### Exact preemption (large)

- Missing: the scheduler requests preemption, but lifted code gives up the core at an SVC or a preemption point. Some counted call-free loops have no check, so this is not arbitrary-instruction preemption.
- Why: code that depends on when a higher-priority thread takes over can run in a different order.
- Where: `runtime/guests/switch/ksched.c`, `core/emit/src/func.rs`.
- Read first: the preemption section of `docs/abi.md`; preserve the emitter's ability to vectorize counted loops where possible.
- Verify: a two-thread test with a high-priority wake-up inside a counted loop; measure the cost with the existing benchmarks.

#### Shared memory on large host pages (medium)

- Missing: a view that fills only part of a host page needs the rest free. Once the shared object is mapped, a second view at a different offset in a host page is refused.
- Why: legal guest layouts can fail on Apple and Android hosts with larger pages.
- Where: `runtime/guests/switch/kmem.c` (`shmem_map`), `runtime/core/vm.c`.
- Read first: the guest and host alignment checks and the existing shared-memory tests.
- Verify: `switch_tests` with `RELIFT_HOST_PAGE=16384` and `65536`; add adjacent mappings and mismatched view offsets and check writes through both aliases.

### Switch 2

Coordinate changes in NVN2 and its services first. The Switch entries above cover shared services.

#### Inline software keyboard and dictionaries (medium)

- Missing: the applet runs text checks through interactive storage and has tests for reject and accept. But `swkbd_start` terminates the inline keyboard mode, and custom dictionaries are not used for suggestions. The SDL panel has a renderer path for on-screen controls; check that flow on Android rather than assuming it needs scripted text.
- Why: a program that uses inline editing cannot open a keyboard, and one that supplies its own word list gets no suggestions from it.
- Where: `runtime/guests/switch/srv_am_swkbd.c`, `runtime/core/textentry*.c`, `runtime/host/window_sdl3.c`.
- Read first: the applet's mode, config and work-buffer formats and the existing tests in `runtime/guests/switch/tests/test_srv_am.c`.
- Verify: add an IPC test for the inline lifetime and one for a custom list. Run a synthetic program that opens, edits, rejects and confirms text with touch controls active.

#### Shading-rate images and palettes on other devices (medium)

- Missing: the NV extension path is wired; the KHR path works if the attachment supports the whole palette at the chosen sample count and the active viewports use the same palette. Otherwise the draw stays at full rate. The palette selected by a shader-written table index is still inferred.
- Why: programs that use coarse rates lose that work saving on the fallback; unsupported modes need a comparison to distinguish speed loss from a picture difference.
- Where: `runtime/guests/switch/nvn/nvn_draw.c` (`nvn_shading_rate_state`), `runtime/guests/switch/nvn/nvn_vk.c` and `runtime/guests/switch/nvn/nvn_pipe.c`.
- Read first: the rate codes in NVIDIA's class header, Vulkan's NV and KHR contracts, and the existing native versus KHR tests.
- Verify: compare image and invocation counts for mixed viewport palettes, multisampled draws and a no-extension host. Use hardware for the shader-selected index.

#### GPU counter reports on unsupported draw paths (medium)

- Missing: reports can already wait for GPU completion without blocking every draw. Types 9 and 14 are not unconditional zeros: some tessellation and transform feedback paths still stop when the host cannot count exactly. Draws converted to lists can also stop on a counter report because the console's count is unmeasured.
- Why: a program may wait on a counter or use it to decide what to draw next.
- Where: `runtime/guests/switch/nvn/nvn_counters.c` (`nvn_counters_begin_draw` and report handling).
- Read first: the query pool and report tests; check which Vulkan capability controls each counter.
- Verify: reset, draw and read back each affected counter with and without the host capability. Compare the converted primitive cases with hardware.

#### The program's own DLSS, translated (large, check first)

- Missing: the replay path dispatches lifted kernels and has a `RELIFT_DLSS_NO_LAUNCH` stop. A known-answer dispatch and a bounded device run are still needed to check the result and show the launch finishes.
- Why: using the original network takes more than translating the kernel; launches on a supported device must finish and produce the right output.
- Where: `gpus/nv`, `gpus/sm86`, `runtime/guests/switch/nvn/nvn_dlss.c`.
- Read first: the recorded launch path and existing kernel known-answer tests. Do not launch an unproven kernel on a device that cannot be reset safely.
- Verify: isolate the dispatch, compare output to a known answer, then run a bounded supervised check on the affected device class.

#### Exact fast matrix operations on more devices (medium)

- Missing: the translator has probed cooperative-matrix paths, including shape-specific paths for RDNA, and an exact software fallback. Shapes or arithmetic that fail a probe still use software. Add a fast path only for an exact match.
- Why: matrix-heavy kernels can remain slow even on devices with matrix instructions.
- Where: `gpus/nv/src/translate/mma.rs`, `gpus/nv/src/translate/mma/rdna.rs`, `gpus/nv/src/translate/host.rs` and the Switch NVN device probes.
- Read first: the layout and arithmetic probes and the fallback's known-answer tests.
- Verify: compare the candidate to the exact path on mixed signs, cancellation, subnormals and special values. Show the unsupported case still takes the fallback and measure the cost of both paths.

#### Speed of a large Switch 2 program (large, check first)

- Missing: the memory mirror and RenderDoc trigger are already in the tree. Measure one in-engine scene before assigning work to GPU replay, shaders or the CPU.
- Why: The slow stage is not known until the same workload has been measured on both sides.
- Where: `runtime/guests/switch/nvn`, `runtime/core/present.c` and `runtime/README.md` (RenderDoc capture).
- Read first: the NVN per-stage timing and the fixed-step pacing settings.
- Verify: use the same input, scene, resolution and graphics options for paired runs. Compare frame time and picture output; prerendered video is not an engine workload.

#### Dull specular highlights on characters (small, check first)

- Missing: there is no isolated draw that shows whether specular lighting differs from hardware. Establish that first, then check the shader instructions, texture interpretation and render state.
- Why: A specular difference can start in the shader inputs or render state, not necessarily in the translated arithmetic.
- Where: `runtime/guests/switch/nvn/nvn_draw.c`, `gpus/nv` and `gpus/sm86`.
- Read first: the draw's captured shader inputs and render targets.
- Verify: compare the same draw with hardware, isolate the first differing value and add a shader or draw test for it.

#### A moved or bare build binary loses its data (small)

- Missing: Shader tables already get stamp and ABI checks when opened, but an unopened table can still be reported as absent without an early startup error. Check which required side files can be found or named when a build is moved. A pipeline cache is optional.
- Why: a built program can get far enough to open a window before the missing data becomes clear.
- Where: `runtime/guests/switch/loader.c`, `runtime/guests/switch/nvn/nvn_shader.c` (`open_table`), `relift/src/build.rs`.
- Read first: asset paths for a normal package and the shader table's fallback search.
- Verify: Start a fixture from another working directory. Move only the executable, then restore it and remove each side file in turn. Compare diagnostics for missing and incompatible required files. Removing only a cache must still work.

#### Console-only values (small to medium, needs a capture)

- Missing: some values are inferred rather than measured on a console. Examples are the vertex registers past the bound count and the shading-rate tile size (palette selection is covered above). The code sets unused vertex attributes to constants; a console test should confirm the rule.
- Why: a wrong inferred value can change a picture without a report.
- Where: `runtime/guests/switch/nvn/nvn_draw.c` and `runtime/guests/switch/nvn/nvn_pipe.h`; look for `inferred:` in the service and graphics code.
- Read first: the source and assumption in the comment for the chosen value.
- Verify: isolate the command in a console test and keep its measured output as a test vector. Until then, leave the value labeled `inferred:`.

### Game Boy and Game Boy Color (`gb`)

#### Cartridge banking and devices (small to medium each)

- Missing: MMM01 lacks complete support. Code that runs from MBC6 cartridge flash is not lifted; the program stops and names the flash. Tilt, the camera image and infrared need host connections.
- Why: ROMs using these mappers need their banking rules and, for some mappers, new devices such as an accelerometer, clock or camera.
- Where: `guests/gb/formats`, `guests/gb/devices/src/lib.rs` and `runtime/guests/gb/exact/exact.c`.
- Read first: Pan Docs and the device library's cartridge interface.
- Verify: run authored mapper fixtures in `relift/tests/e2e_gb.rs` or permitted public test ROMs through `scripts/ci/gb-corpus.sh`.
- **Good first issue:** MMM01 banking.

#### Game Genie ROM window aliases (medium)

- Refused today: a physical byte visible through two CPU ROM windows (such as MBC5 bank zero), the MBC1 remapped lower window, and MBC6 split apertures. Cartridge headers and unsupported mapper layouts are also refused.
- Deferred design, in order: (1) compile and deduplicate address/offset-qualified codes; (2) enumerate mapper windows and check guards against original bytes; (3) preserve ROM bytes, geometry, header, and save identity; (4) share a read view for discovery and emitted fetches, including instruction boundaries; (5) distinguish aliased AOT units and key caches by overlay digest; (6) apply the view after the device resolves the ROM mapping; (7) include documented DMA and passive bus reads without changing timing; (8) compile out the view when no codes are active; (9) prove only the addressed window changes in code and data on MBC5, MBC1, and MBC6; (10) require alias and guard mutations to fail, and check no-code emitted bytes and symbols.

#### MBC2 upper SRAM data lines (console measurement)

- Partial: `mbc2:0xA000` has lifted low-nibble storage and RAM-enable tests plus [Mooneye full-byte results on a genuine MBC2A](https://github.com/Gekkio/mooneye-test-suite/blob/31510e12eea6286d36eea060a6adde755e1067aa/emulator-only/mbc2/bits_unused.s). This does not establish the CPU-visible D4–D7 values for other board or bus conditions: [Game Boy Complete Technical Reference](https://github.com/Gekkio/gb-ctr/blob/8a7a0128e6cf3ca59cdfdf802d08cf9c53c01d21/chapter/cartridges/mbc2.typ#L100-L106) reports them undriven, usually high but not guaranteed.
- Verify: on MBC2 and MBC2A, read the full byte after driving different upper bus bits during the preceding access; compare the enabled SRAM window and its mirrors, with disabled reads as a control.

#### Link cable, printer and infrared (medium)

- Missing: the device library handles the local serial registers and timing, and the test harness can capture bytes. The built program has no endpoint for another instance or a printer and no host link for infrared.
- Why: link features cannot communicate with another device.
- Where: `guests/gb/devices/src/lib.rs` and `runtime/guests/gb/exact/gbmain.c`.
- Read first: Pan Docs on serial and infrared; agree on a transport first.
- Verify: two headless programs exchange bytes using internal and external clocks, then still pass the public serial test ROMs.

#### TAC enable and clock-select edges by model (console measurement)

- Open: [Pan Docs](https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/Timer_Obscure_Behaviour.md#relation-between-timer-and-divider-register) says that disabling TAC with the selected divider bit high ticks TIMA on monochrome models but not on CGB. [AntonioND's CGB test notes](https://github.com/AntonioND/gbc-hw-tests/blob/631e60000c885154a8526df0b148847f9c34ce42/timers/tac_set_everything/GBC_1.txt) give the DMG rule for this case. The accompanying SRAM captures agree on all 4,096 enabled-to-disabled cells at normal speed across DMG, Pocket, two CGB units and two AGB units. The color units also agree with one another at double speed. Exact CGB revisions are not identified by these captures.
- Observed in Relift: an authored cartridge seeded TIMA to `0x34` and wrote TAC `0x07` then `0x03` before the next natural timer tick. The low-divider-bit control left TIMA unchanged. With the selected bit high, TIMA read `0x35` on DMG, SGB, SGB2, CGB0, CGB and CGB-E in both dev and release. This is a lifted observation, not a new hardware measurement. The device model stays unchanged.
- Verify: run the full TAC enable/disable and clock-select matrix at both speeds on revision-identified hardware before closing the timer headings. The two published CGB captures disagree in 111 normal-speed and 112 double-speed disabled-to-enabled cells. The two AGB captures disagree in 640 and 638 such cells, respectively, and in 16 enabled-to-enabled cells at each speed. Record the TAC pair, divider phase, TIMA seed and IRQ result for each disagreement; do not generalize a single console's behavior.

#### Game Boy PPU mode boundaries and OBJ selection

- `ppu.mode2`: the authored 11-object [Pan Docs OAM layout](https://gbdev.io/pandocs/OAM.html) now passes on DMG, CGB, CGB-E and AGB. The [Mooneye ordinary Mode 2→3 probe](https://github.com/Gekkio/mooneye-test-suite/blob/8d742b9d55/acceptance/ppu/intr_2_mode3_timing.s) passes on DMG and CGB compatibility. First-line exceptions pass on DMG (`lcdon_timing-GS`) and CGB compatibility (`lcdon_mode_timing`); both cartridges have `$0143=00`. For native color revisions, capture LY, STAT mode, OAM readability and Mode 3 entry from the LCDC enable write through the next ordinary Mode 2. Do not reuse monochrome or compatibility expected bytes as a native-color oracle.
- `ppu.mode0`: record the Mode 3→0 edge and next Mode 0→2 edge on the same ordinary visible line. Check that the measured HBlank is `376 - mode3_dots`, with a no-window/no-OBJ control and a WX=0 window at each fine SCX value 1–7. Use a dot-resolved trace or phase-stepped STAT reads; an image alone cannot determine HBlank length.
- `ppu.mode3` and `ppu.rendering.mode-3-length`: on the same numbered visible line, measure the Mode 2→3 and Mode 3→0 edges for baseline, fine SCX 0–7 with no window, an interior WX comparison, WX=0 with fine SCX 1–7, and a ten-OBJ worst-case layout. Hold WY, LCDC and model constant between controls; publish the OAM X positions and count each sprite fetch penalty as well as the total. Compare ordinary cases to [Pan Docs Rendering](https://gbdev.io/pandocs/Rendering.html#mode-3-length); use independently captured hardware timing for undocumented interactions rather than treating output from the device library as the expected result.

#### Game Boy HBlank DMA cadence and cancellation (`dma.hdma`, `0xFF55`)

- [AntonioND’s fine timing probe](https://github.com/AntonioND/gbc-hw-tests/tree/631e60000c885154a8526df0b148847f9c34ce42/dma/hdma_timing_fine) arms **two** blocks (`FF55 = $81`). The CGB and GBA SP saves both start `04 B9`: the first byte samples TIMA, the second counts `INC A` instructions between the LY 11 and LY 13 interrupt handlers. The count alone cannot separate a transient read-phase shift from elapsed CPU stall time. Repeat the same LCD-on start with **one** block (`$80`) and a no-transfer control, at both speeds. Trace the last CPU fetch before the block and the first after it. Sweep read delays by one M-cycle and save TIMA and STAT immediately after resumption and again exactly one frame of instructions later without resynchronizing to LY. Record the hardware revision, transfer start phase and copied VRAM bytes with each pair.

- Open: lift an already-armed transfer that brackets the last VBlank and first Mode 3→0 boundary, measures the scheduled block's CPU pause, and observes a complete resumed block at the first eligible HBlank after HALT. The immediate FF55-write path is not evidence for the scheduled path.
- Cancel readback is disputed. [Pinned Pan Docs](https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/VDMA.md#bit-7--1-hblank-dma) says the remaining count is retained. [SameSuite hardware cases](https://github.com/LIJI32/SameSuite/tree/40f608914f965116e7b6f37637b56572e3b28004/dma) and [AntonioND captures](https://github.com/AntonioND/gbc-hw-tests/tree/631e60000c885154a8526df0b148847f9c34ce42/dma/hdma_start) include cancels whose readback instead reflects the written low bits. Preserve those model-scoped results, and measure pre-write/reported counts and actual VRAM for multiple cancel values and phases at both speeds before closing either row.

#### Game Boy plain OAM read corruption by scan phase

- `ppu.oam-corruption-bug.read-corruption`: a lifted `LD A,[HL]` completes at the documented isolated read phase of the [seven-NOP DMG-B observation](https://github.com/LIJI32/SameBoy/discussions/750). At that phase [Pan Docs](https://gbdev.io/pandocs/OAM_Corruption_Bug.html#read-corruption) supplies the `b | (a & c)` first word; the report identifies the two affected OAM rows. The 160-byte snapshot, LCD-off control and CGB/AGB immunity are tested. For the remaining phases, shift the same plain read one M-cycle at a time from the first to the last row on ordinary visible lines and the first scan after LCD enable. Retain the full before/after 160-byte captures keyed by DMG revision, exact LCDC-relative dot and STAT mode; compare multiple nondegenerate seed patterns to distinguish the multi-row cases. The published six-NOP POP capture is not a complete plain-read matrix.

#### Game Boy OAM tail `$FEA0–$FEFF` by revision (console measurement)

- [Pan Docs](https://gbdev.io/pandocs/Memory_Map.html#fea0feff-range) documents monochrome zero when accessible, blocked reads and corruption, and repeated address nibbles on CGB-E and AGB. It does not specify the RAM decode and mask for each CGB revision 0–D. The pinned `gbc-hw-tests/memory/oam_echo_ram_*` captures provide CGB-E and AGB reference bytes, not a substitute for early-CGB captures.
- Verify with `ppu-oam-tail-revision`: record all 96 bytes after complementary and walking-bit writes, including alias checks between the three 32-byte ranges. Capture with LCD off, in Modes 0/1, and at known blocked Mode 2/3 dots; on monochrome models also dump OAM before and after blocked accesses. Retain captures keyed by console revision and native or compatibility mode before asserting the early-CGB masks or closing the row.

#### CGB palette ports in DMG compatibility mode (console measurement)

- [`0xFF68` BGPI](https://gbdev.io/pandocs/Palettes.html#ff68--bcpsbgpi-cgb-mode-only-background-color-palette-specification--background-palette-index): native index masking and auto-increment are proven. DMG-header `boot_hwio-C` establishes the power-on `$C8` sample separately; it does not establish guest writes or index progression in compatibility mode. With a DMG header on CPU-CGB 0, B, C and E, read BGPI after normal boot, then write `$00/$3F/$40/$80/$BF/$FF`, read back every value, and read again after BGPD reads and writes with bit 7 clear/set. Repeat with a CGB header as a native control and compare the monochrome-hardware read/ignored-write case.
- [`0xFF69` BGPD](https://gbdev.io/pandocs/Palettes.html#ff69--bcpdbgpd-cgb-mode-only-background-color-palette-data): native read/write, Mode 3 locking and auto-increment are proven, and the lifted compatibility read with the LCD off yields `$FF`. The open clause is whether compatibility writes leave displayed BG palette data unchanged. On CPU-CGB 0, B, C and E in DMG-header mode, start from a stock palette and show all four BG/window indices; attempt contrasting `$00/$FF` low/high color bytes at each BGPI index with LCD off, then during Mode 0, and compare physical pixels to a no-write capture. Record BGPD reads and BGPI progression at the same points; a native CGB-header control must show the writes changing the matching colors.
- [`0xFF6A` OBPI](https://gbdev.io/pandocs/Palettes.html#ff6a--ocpsobpi-cgb-mode-only-obj-color-palette-specification--obj-palette-index): native masking and progression are proven. DMG-header `boot_hwio-C` establishes the power-on `$D0` sample, not compatibility writes or increment gating. On CPU-CGB 0, B, C and E in DMG-header mode, write/read `$00/$3F/$40/$80/$BF/$FF` and sample after OBPD reads and writes, with increment both disabled and enabled. Repeat with a CGB header as a native control and compare the monochrome-hardware read/ignored-write case.
- [`0xFF6B` OBPD](https://gbdev.io/pandocs/Palettes.html#ff6b--ocpdobpd-cgb-mode-only-obj-color-palette-data): native independent OBJ writes, Mode 3 locking and index wrap are proven, and the lifted compatibility read with the LCD off yields `$FF`. The open clause is whether compatibility writes leave both OBJ palette selections unchanged. On CPU-CGB 0, B, C and E in DMG-header mode, draw opaque indices 1–3 for both OBJ palettes; attempt `$00/$FF` low/high data bytes through each OBPI slot while LCD is off and in Mode 0, then compare physical pixels to a no-write capture. Record OBPD reads and OBPI progression; a native CGB-header control must show the intended OBJ colors changing independently of BG.
- The [published table](https://github.com/gbdev/pandocs/issues/673#issuecomment-5656462749) is from one CPU-CGB-D on a plain flash cartridge, not an exposed Relift revision. It reports `$FF` reads and ignored data writes in DMG compatibility mode, contrary to the implication of the Palettes page. Its BGPI/OBPI start values are explicitly emulator-derived. Neither source settles the above writes, palette effects and progression across 0, B, C and E; archive raw console reads and raster captures keyed by revision and boot mode before promoting these rows.

#### Super Game Boy presentation and input (small to medium)

- Missing: `sgb` and `sgb2` select hardware models in the device library, but the host bridge gives it one button state and exposes the handheld frame. Prove the packet-level behavior first; there is no host path for the border or SGB multiplayer.
- Why: A handheld image and one controller do not exercise the console presentation and multiplayer path.
- Where: `guests/gb/devices/src/lib.rs` and `runtime/guests/gb/exact/gbmain.c`.
- Read first: Pan Docs on SGB packets and the `samesuite_sgb` CI cases.
- Verify: test a palette packet, a visible border and an independent second controller against known answers, not just post-boot register state.

#### Game Boy console measurements by coverage ID

Keep these rows open until the named measurement is available from hardware or an independently verified public capture. Existing measurements above may constrain only one phase or revision.

- `hw.echo`: on DMG compare ordinary MBC versus the flashcart-interference setup; capture both directions of echo writes, unmapped endpoints and preceding bus values.
- `mem.memory-map.fea0-feff-range`, `0xFEA0`: capture the full tail shadow, complementary writes and blocked reads, split by revision and native/compatibility mode; CGB-E/AGB captures do not settle early CGB.
- `ppu.pixel-fifo.the-window`, `ppu.window`, `ppu.window.window-rendering-criteria`, `0xFF4A`, `0xFF4B`: record pixels, WX/WY write dots and STAT edges for same-line WX retrigger, inserted color zero, and the WY comparator or row-counter hold/reset before and after the boundary. Vary fine SCX, and run an interior-window control.
- `ppu.pixel-fifo.object-fetch-canceling`: vary the final OBJ fetch position by one dot and capture the last output pixel and STAT edge on monochrome and color models. Existing palette-change tests observe a stall but not this cancellation.
- `ppu.scrolling.mid-frame-behavior`, `0xFF42`: reproduce the known CGB-D Mealybug divergence and get a matched CGB-E trace, separating low/high bitplane sampling from alternate SCX and OBJ overlap.
- `ppu.palettes.rgb-translation-by-cgbs`, `ppu.palettes.rgb-translation-by-gbas`: measure calibrated RGB555 ramps and mixed colors on revision-identified displays at a fixed exposure/white point. Preserve intermediate levels and report the panel separately from signal conversion.
- `ppu.oam-corruption-bug.oam-corruption-bug`, `ppu.oam-corruption-bug.accurate-description`, `ppu.oam-corruption-bug.affected-operations`, `ppu.oam-corruption-bug.corruption-patterns`, `ppu.oam-corruption-bug.read-corruption`, `ppu.oam-corruption-bug.read-during-increase-decrease`: capture all OAM bytes at each affected scan phase, across DMG revisions and color immunity controls. Separate plain reads, mixed read/IDU, stack/IRQ and opcode/operand fetches; use distinct before-data patterns and cover first/last rows and first scan after LCD enable.
- `dma.oam-dma-transfer.oam-dma-transfer`, `dma.oam`, `0xFF46`: capture the moving DMA byte and CPU read/write outcome at controlled active Mode 2/3 offsets for each relevant source bus and speed; separate native color, compatibility and monochrome.
- `ppu.mode2`, `0xFF45`: on revision-identified hardware trace LCD enable through first and ordinary Mode 2; for LYC=0 and a nonmatching control log the coincidence latch, STAT IRQ edge and LY readback separately.
- `cpu.reducing-power-consumption.the-bizarre-case-of-the-game-boy-stop-instructio`, `cpu.reducing-power-consumption.not-using-cgb-double-speed-mode`, `0xFF4D`: probe power/wake and ambiguous STOP branches, then measure DIV freeze, speed switch pause, LY/raster and VRAM/OAM access across active-display STOP at both directions and multiple IME/IF/KEY1 states. The existing branch and KEY1 mask tests do not measure power or display disruption.
- `timer.timer-and-divider-registers.timer-and-divider-registers`, `timer.timer-obscure-behaviour.timer-obscure-behaviour`, `timer.timer-obscure-behaviour.relation-between-timer-and-divider-register`: capture the conflicting TAC edge cells on identified CGB/AGB revisions as described above, with before/after TIMA and IF and both speeds.
- `serial.gameboy-printer.command-2-start-printing`: capture status and timing for busy, completion and errors from a real printer; an on-screen preview does not prove the hardware response. Host output remains a separate UI dependency.
- `cgb.ir.signal-fade`, `cgb.ir.obscure-behavior`: sweep light intensity/duration and ambient interference; trace receive latency, fade and recovery after the RP `$00` to `$C0` enable transition by revision.
- `apu.ch1`, `apu.ch2`, `0xFF12`, `0xFF17`, `0xFF21`, `0xFF26`, `apu.audio-details.obscure-behavior`: capture live nonzero envelope pace and direction-change writes, duty/phase and NR52 power-cycle starts at both DIV phases. Distinguish digital generator state from DAC fade/HPF, with named revisions and before/after sample windows.
- `apu.ch4`: capture noise-width switching lockup/recovery and phase-aligned delayed retrigger output. The separate `0xFF23` procedure below also requires NR52 lifetime and LFSR/noise output.
- `apu.audio-details.dacs`, `apu.audio-details.game-boy-advance-audio`: measure DAC intermediate levels, zero-level bias/offset, turn-off fade and frequency response at a stated circuit/output boundary on named hardware. AGB test coverage also needs a separately specified unavailable-feature control.
- `boot.power-up-sequence.common-remarks`: compare cold power-up RAM distributions and short power-interruption retention, separately for WRAM, HRAM and batteryless cart RAM; record interruption time and hardware revision.
- `sgb.sgb-vram-transfer.transfer-time`: change a distinguishable tile payload at successive frame offsets on original SGB/SGB2; capture which chunks are accepted and when display state updates against the documented five-frame interval.
- `map.mbcs.mbc-timing-issues`, `map.ems`: measure address/data settling on named boards; for EMS record startup, register decode, mapping and SRAM behavior with the PCB revision. Functional mapper defaults are not electrical evidence.
- `map.huc3`, `huc3:io0x0D`: record command/busy/ready transitions and response latency; capture speaker writes and output separately for the mapper row.
- `0xFF0F`: sweep a CPU IF write against the same hardware request cycle, timer plus at least one independent source, and retain IF plus dispatch results one cycle before and after.
- `0xFF68`, `0xFF69`, `0xFF6A`, `0xFF6B`: follow the compatibility palette-port procedures above; record index masks/progression and visible BG/OBJ effects independently on identified revisions. The CPU-CGB-D report does not settle other revisions.
- `mbc3:0x4000`, `mbc3:0x6000`: capture selector/alias decode on ordinary, timerless and MBC30 hardware, and distinguish an exact `$00,$01` latch from lone/repeated `$01` and unrelated writes across an elapsed second.
- `mbc7:0x4000`: sweep the second enable byte on named boards with an independent first-gate control, testing both EEPROM and accelerometer effects. `$40` versus `$00/$41` is not a full decode.

Do not count the following as confirmed console-only or software-ready. `dma.vdma.boot-up-state` lacks a specified boot counter state; find a public first-transfer trace with untouched counters or capture it. `boot.power-up-sequence.power-up-sequence`, `boot.power-up-sequence.monochrome-models-dmg0-dmg-mgb`, `boot.power-up-sequence.dmg0`, `boot.power-up-sequence.super-game-boy-sgb-sgb2`, `boot.power-up-sequence.color-models-cgb0-cgb-agb0-agb`, `boot.power-up-sequence.size`, `boot.power-up-sequence.behavior` and `boot.power-up-sequence.cgb0` need an approved first-party boot scope and a suitable oracle, not only a visit to a console. `boot.power-up-sequence.scrapped-palette-switching-menu` and `boot.power-up-sequence.bypass` need a scope decision for historical firmware or physical interposers. `sgb.sgb-functions.snes-foreground-sprites` and `sgb.sgb-command-undocumented.stubbed-commands` need an explicit prototype/revision scope: retail no-op results cannot answer the wider question.

### Game Boy Advance (`gba`)

#### Discovery of code copied into EWRAM (medium)

- Missing: analysis already lifts some RAM copies, including a tested DMA3 copy into EWRAM. Test code copied into EWRAM by other means and entered through a register branch; the DMA3 case does not cover those transfers.
- Why: the program stops as soon as it enters copied code that was not lifted.
- Where: `guests/gba/analyze`, `cpus/arm32/analyze`; compare the build-time boot trace in `core/analyze`.
- Read first: how the analyzer assigns a copied range its runtime address and follows the transfer into it.
- Verify: build and run a synthetic ROM with that copy and transfer. Check `--stats` for `misses 0` and verify the copied routine's result.

#### Sound unit: sample alignment over a full program run (small, check first)

- Missing: register scripts check the mixer but do not check whether sample timing stays aligned with the oracle across a full run.
- Why: A small clock error can accumulate even if short mixer tests pass.
- Where: `runtime/guests/gba/apu.c`, `runtime/guests/gba/run/gbamain.c`, `runtime/guests/gba/tests/test_apu.c`, `check/oracle/nba`.
- Read first: the sample clock and WAV recording path on both sides.
- Verify: replay the same inputs at the same guest cycles and identify the first mismatch without realigning in the middle.

#### Cartridge GPIO and sensors (medium)

- Missing: cartridge-space reads go to ROM, save memory or EEPROM; the cartridge GPIO registers and device protocols are not modeled. The GPIO-looking serial register is a different port.
- Why: cartridges with a clock, solar sensor, gyroscope, tilt sensor or rumble do not get the expected signals.
- Where: `runtime/guests/gba/mem.c`, `guests/gba/formats` and the host input model.
- Read first: GBATEK's GBA cartridge GPIO and individual sensor protocols.
- Verify: a synthetic ROM reads a deterministic clock or sensor input and checks control, direction and data bits against the documented response.

#### Serial and link cable (medium)

- Missing: `serial_set` keeps register bytes and pin masks; it does not schedule a transfer, clear the start bit on completion or raise a serial interrupt. The multiboot SWI does not transfer data either.
- Why: link features, multiboot and wireless adapters cannot communicate.
- Where: `runtime/guests/gba/io.c`, `runtime/guests/gba/bios/swi.c` and the scheduler.
- Read first: GBATEK's serial modes; agree on a transport with the maintainer.
- Verify: two headless programs exchange a word, with busy-bit and IRQ timing checked; follow with a multiboot test.

#### BIOS sound-driver calls (small each)

- Missing: the high-level BIOS dispatch does not implement the sound-driver calls `0x1A` to `0x1E` and several later calls. Some implemented sound calls are partial.
- Why: software using the BIOS sound driver can lose sound or misbehave.
- Where: `runtime/guests/gba/bios/swi.c`, `runtime/guests/gba/run/cpu.c`, `runtime/guests/gba/tests/test_irq.c`.
- Read first: GBATEK and public console records. Do not use dumps of BIOS code.
- Verify: add a hand-built input for each implemented call and check registers, written memory, cycles and IRQ behavior.

#### Missed code: hot-load and discovery recall (medium)

- Missing: a shipped miss stops with a report, and the GBA build is not connected to the development hot-loader. CI does not compare discovery recall with executed instructions on a public corpus.
- Why: every missed entry is a stop. A recall check catches regressions across ROMs.
- Where: `guests/gba/analyze`, `cpus/arm32/analyze`, `relift/src/gba.rs`, `relift/src/dev.rs`.
- Read first: GBA's missed-code path and the development build's hot-load unit contract.
- Verify: compare oracle traces with discovered addresses in `check/` only; report recall and check that no emitted instruction overlaps a different executed instruction.

#### Timing accuracy (medium to large)

- Missing: contention and prefetch have models, and tests use console records; some BIOS event positions are estimates. More hardware timing cases are needed for PPU memory contention and prefetch, not a second bus model.
- Why: timing differences can shift an interrupt past the instruction that expects it.
- Where: `runtime/guests/gba/contend.c`, `runtime/guests/gba/bus.c`, `runtime/guests/gba/dma.c`, `runtime/guests/gba/bios/swi.c` and `runtime/guests/gba/tests`.
- Read first: GBATEK timing and `runtime/guests/gba/tests/console_timing.h`.
- Verify: add console traces for a specific contention or BIOS timing gap, then replay them with the existing ones unchanged.

#### Green swap (small)

- Missing: the PPU keeps the green-swap register bit but does not swap the green components of adjacent output pixels.
- Why: a program using the display effect draws different colors.
- Where: `runtime/guests/gba/ppu/ppu_io.c` and the scanline output path.
- Read first: GBATEK's Green Swap register and the `gba` coverage notes.
- Verify: draw known colors on adjacent pixels and compare enabled and disabled frames with hardware, including a write during a scanline.

### Nintendo 64 (`n64`)

#### Open coverage rows

The IDs below are the partial and missing rows in [N64 coverage](docs/coverage/n64/).
`Now` means the existing evidence is sufficient. `Work` names software that can proceed
without hardware, even if a separately listed measurement remains necessary for full closure.
`Console` identifies a missing reference result or a scope boundary, not a request to
obtain hardware or dumps. Rows marked scope-bounded are not a worklist for protected boot.

Public descriptions and emulator implementations do not substitute for unreported measurements.

##### Disk

- `cmd.0x06` — Set the standby time. **Console:** Host countdown test passes, but ares and Mupen64Plus disagree on ASIC_DATA[8] polarity and standby limits. Trace active-to-park timing for 0, 1, 16, 17 and 255 with bit 8 toggled, including rewrites during countdown. [Reference](<https://n64brew.dev/wiki/64DD/Commands>).
- `cmd.0x07` — Set the sleep time. **Console:** Host countdown test passes, but ares and Mupen64Plus disagree on ASIC_DATA[8] polarity and ares clamps at 0x96. Trace parked-to-stopped timing at 0, 1, 0x96, 0x97 and 255, toggling bit 8 and rewriting while parked. [Reference](<https://n64brew.dev/wiki/64DD/Commands>).
- `cmd.0x15` — Set the LED blink rate. **Console:** Host tests verify the two nonzero fields update independently and report activity, not blinking. Measure optical on/off durations with 0x0208 versus 0x0802, zero-half controls, and end-of-access/idle transitions. [Reference](<https://n64brew.dev/wiki/64DD/Commands>).
- `cmd.timing` — Command, seek and spin-up durations. **Console:** Fixed/linear estimates and passing functional tests are not a timing oracle. Timestamp command-write to MECHA IRQ and BM handoffs across seek distance/head/zone, active versus parked versus stopped, and first versus following sectors. [Reference](<https://n64brew.dev/wiki/64DD/Interface>).
- `bm.c1` — C1 error flags (retail error table). **Console:** The error table makes both C1 single/double bits assert per marked read block; NO_C1 is stored but not used there. Measure BM_STATUS/ERR_SECTOR, IRQ and delivered payload for clean, one-/two-symbol and uncorrectable sectors, with NO_C1 toggled. [Reference](<https://n64brew.dev/wiki/64DD/Interface>).
- `drive.mseq` — Microsequencer program load and enable. **Console:** RAM readback passes; the enable write only latches a bit and does not drive BM. Need a documented diagnostic microprogram or drive traces comparing normal/non-operating programs and enable off/on against SEQ_STATUS, BM IRQ and sector data. [Reference](<https://n64brew.dev/wiki/64DD>).

##### Modes

- `vr4300.exc.6` — Exception code 6 IBE. **Console:** The NEC manual defines IBE for board-signaled instruction bus faults; the runtime enum and missing-code dispatch are not that signal. Need N64 fetch/refill Cause/EPC/BD/RI_ERROR and progress at a verified faulting address, with mapped and zero/open-bus controls. [Reference](<https://archive.org/details/bitsavers_necmips199icroprocessorUsersManual_15736077>).
- `vr4300.exc.7` — Exception code 7 DBE. **Console:** The data bus returns a value and RI flags rather than DBE. Need Cause/EPC/BD, retained load destination or store memory, and RI_ERROR on real synchronous load/refill/unbuffered-store faults; zero/open bus and buffered-store interrupts are distinct. [Reference](<https://archive.org/details/bitsavers_necmips199icroprocessorUsersManual_15736077>).
- `vr4300.irq.pre-nmi` — Pre-NMI line (IP4) and the reset button. **Console:** Recorded cartridge test observes IP4 and reboot after release; Nintendo documents at least 0.5 s before NMI. Measure IP4 latency and reset edge on short/long holds during safe SI polls versus idle, also in disk mode, before tightening the model. [Reference](<https://ultra64.ca/files/documentation/online-manuals/man-v5-1/caution/caution/index6.htm>).
- `vr4300.quirk.load-delay` — Load delay interlock. **Work:** A lifted cached LB/ADDIU fixture checks the nemu64-test result: the source-register and encoded-destination matches each add one cycle per pair, versus an independent pair. Lifted LD/LWC1 and LD/LDC1 each add one cycle when using the loaded GPR as the base, but do not stall when only the encoded FPR number matches. Lifted MFC1/ADDIU does not stall on the loaded value. The dynamic_ld cartridge measures one extra cycle for a dependent bound JR/JALR target even when a nonmatching WatchLo forces the guard and the load overwrites the target register. Shadow returns and unbound successors remain open. For a console comparison, keep the operand and mapped physical code fixed and vary constant vs register jump target, taken vs annulled slot, and whether the successor consumes the loaded GPR. Record Count and destination values, then phase a Compare interrupt across the slot and record Cause/EPC/BD and post-return values. [Reference](<https://raw.githubusercontent.com/thelemmy/nemu64-test/9a8b9f7d94ee2f6f57d7feed70c98c22cdc30e6c/src/tests/timing/mod.rs>).
- `vr4300.quirk.mult-bug` — Multiplication bug (interrupt at a multiply). **Console:** The published consecutive-COP1 workaround is not an interrupt-at-multiply result oracle. Record second MUL.S/D raw bits at 0–2 gap cycles with zero/NaN/Inf, and Compare IRQ phase across MULT/MFHI/MFLO with HI/LO, Cause/EPC and no-IRQ controls on affected and fixed PRIds. [Reference](<https://n64brew.dev/wiki/VR4300#Multiplication_Bug>).
- `vr4300.quirk.cop0-hazard` — COP0 hazards and the latch. **Console:** Unused-register latch, Wired-to-Random delayed restart, annulled slots and six Count write-to-read seeds are tested; lifted tests verify all 64 Wired decrement/wrap paths. Read Count immediately and at consecutive instruction offsets after DMULTU; cross Compare on either side of a write, capture raw Count and Cause.IP7 and the exception entry PC for normal and delay slots. [Reference](<https://raw.githubusercontent.com/thelemmy/nemu64-test/9a8b9f7d94ee2f6f57d7feed70c98c22cdc30e6c/src/tests/cop0/mod.rs>).
- `vr4300.timing` — Pipeline cycle counts. **Console:** Cached integer and COP1 dependency tests pass; lifted Count probes verify 21 published MULT/DIV-to-MFLO timing combinations. Measure Count deltas and issue/retire-visible boundaries on aligned cached and uncached instruction/data sequences, with and without timed PI DMA; use identical idle and independent-instruction controls to identify contention and boundary effects. [Reference](<https://raw.githubusercontent.com/thelemmy/nemu64-test/9a8b9f7d94ee2f6f57d7feed70c98c22cdc30e6c/src/tests/timing/mod.rs>).
- `rsp.pipeline-timing` — RSP pipeline stalls and dual issue. **Console:** Lifted DPC probes cover scalar/vector dependencies, the exact two-cycle load/store conflict and MTC2-to-VRCP e4 versus e12. Capture DPC-clock deltas across known IMEM alignment and both branch outcomes for target/delay-slot pairing, then sweep coprocessor/DMEM contention and first/last issue boundaries against an idle control. [Reference](<https://n64brew.dev/wiki/Reality_Signal_Processor/CPU_Pipeline>).
- `rdp.timing` — RDP command timing and pipe busy counters. **Console:** Partial: incremental list fetch, freeze, TMEM backpressure, free-running DPC_CLOCK and separately resettable pipe/busy counters have code and host assertions. Need cycle-stamped DPC_CURRENT/STATUS/CLOCK/CMD_BUSY/PIPE_BUSY/TMEM_BUSY and DP IRQ traces for NOP, TMEM load and draw-to-SyncFull on XBUS and RDRAM, including RDRAM contention; documented counter meanings do not supply full per-command timing. [Reference](<https://n64brew.dev/wiki/Reality_Display_Processor/Interface>).
- `rdp.crash` — RDP crash (invalid command state). **Console:** Lifted lists exercise the renderer's depth-test and 4-bit FILL faults: the first fault is reported once, and the guest snapshot after submission shows FREEZE with DP IRQ clear. The otherwise identical 16-bit FILL control draws and raises DP IRQ. Other hazards, the exact fault point, pointer/status behavior and freeze timing still need hardware traces. [Reference](<https://n64brew.dev/wiki/Reality_Display_Processor/Hazards>).
- `rdp.exactness` — Bit-exact pixel output of the whole pipeline. **Console:** Lifted framebuffer fixtures prove particular combiner, copy, alpha and draw cases only. Capture raw framebuffer and hidden coverage for alternating neighboring texels, the first/last pixel, first-cycle COMBINED, two-cycle memory color, alpha and Texel1 lookahead, plus repeated edge/noise runs from identical controlled initial state. [Reference](<https://n64brew.dev/wiki/Reality_Display_Processor/Hazards>).
- `vi.pixel-advance` — VI pixel advance. **Console:** The register is preserved and passed through, not a demonstrated scanout effect. Published hardware gradient shows tiling versus smooth output for one configuration; need same-pattern output or fetch-window traces for values 0-15 across pixel sizes, AA/scaling, and horizontal start/end before implementing the mapping. [Reference](<https://n64brew.dev/wiki/Video_Interface>).
- `vi.test-mode` — VI test address and staged data. **Console:** With VI stopped, the fourth slot commits the two pixel words and the low byte of the third slot. [PureMetal F-VI-17, p. 93](<https://raw.githubusercontent.com/ajtaji/PureMetal-N64-Demo-Cartridges/c942e72f9e7ad63bcea1e3ec1c2b5c6180b3cd50/docs/N64%20Hardware%20Findings.pdf#page=93>) and [Accu64 2720](<https://github.com/rcombs/Accu64/blob/8494c4b19ebe995d5829306d9a86ee1c996bd817/docs/qualification/vi-replicate.md#staged-vi-writes>) agree. The diagnostic store is still separate from scanout. Repeat the tagged line at CURRENT 162 and 174 with TEST_MODE and KILL_WE varied independently; capture all 128 slots and the output pixels while sweeping the final CPU store across a VI fetch. Stopped snapshots at 184 do not establish live arbitration.
- `ai.bitrate-regs` — Bit rate divider changes the output. **Console:** Tests establish modeled readback/free-running serial state and stop/resume at zero, not emitted DAC samples at nonzero short bit rates. Capture DATA, BCLK, WCLK and resulting sample words with asymmetric left/right bit patterns while holding DACRATE fixed, sweeping undersupplied and normal BITRATE, and changing divider mid-frame; record DAC revision. [Reference](<https://n64brew.dev/wiki/Audio_Interface>).
- `si.dma.4byte` — SI 4-byte DMA forms. **Console:** Published 4B operations are short SI bus transactions through the shared latch, not RDRAM DMA; implementation and host assertions cover that functional distinction. Need timestamps for busy assertion/release, read latch visibility and IRQ for both directions, and ordering versus concurrent 64-byte DMA and direct RAM writes; trace ordinary Joybus RAM only. [Reference](<https://n64brew.dev/wiki/SI>).
- `si.bus-access` — CPU word access to PIF RAM and PIF ROM addresses. **Console:** Scope-bounded: ordinary CPU word access to Joybus RAM is modeled and tested; internal ROM reads are placeholders, not reproduced behavior. The N64 lane owns post-boot bus behavior. On an already running original console, compare aligned word reads at documented PIF RAM mirrors and ROM-window addresses with a known latch value, then record SI/MI IRQ before and after the reads and 4-byte readback. This observes the product interface only; it neither reads protected firmware nor proves boot-ROM execution. [Reference](<https://n64brew.dev/wiki/SI>).
- `pif.boot.hle` — Boot by the console's PIF, IPL1, IPL2, IPL3. **Console:** Scope-bounded: test verifies modeled cartridge-entry memory and boot words, and the path can use lifted cartridge code for supported inputs; that is not proof of the actual console's complete boot chain. The N64 lane owns the public cartridge-entry state. A source-authored payload entered normally on original hardware can record initial registers, public boot words and available memory for cold/warm entry. This comparison does not inspect or reproduce protected firmware or establish equivalence of the complete boot chain. [Reference](<https://n64brew.dev/wiki/ROM_Header>).
- `pif.boot.cic-6105` — CIC 6105 and 7105. **Console:** Scope-bounded: shared 6105/7105 variant ID exists but the ordinary format verification boundary returns unsupported (explicit 6105 assertion); variant metadata does not establish protected boot behavior. The N64 lane owns the public entry-state comparison: on normal launches with known stock 6105 and 7105 boards, record the public entry registers and boot words of a source-authored payload. The comparison does not inspect, reimplement, or test bypasses of the boot protection. [Reference](<https://n64brew.dev/wiki/ROM_Header>).
- `pif.boot.cic-7102` — CIC 7102. **Console:** Scope-bounded: 7102 is identified in format code and remains unsupported by its format-check boundary; current generic format tests do not prove a 7102 boot end state. The N64 lane owns the public entry-state comparison: record the public entry registers and boot words of an ordinary source-authored payload on a normally booting 7102-equipped console, alongside another normally booting PAL board as control. Do not investigate the protected validation path. [Reference](<https://n64brew.dev/wiki/ROM_Header>).
- `pif.boot.cic-8303` — CIC 8303 (64DD). **Console:** Disk-only and supplied-IPL launches have synthetic fixtures, and the runner selects the disk variant ID. The fixtures verify the disk launch end states, not console boot-chip behavior. Compare public disk-program entry registers, boot words and first visible drive status on a normal stock drive launch and the lifted synthetic startup control; do not inspect protected validation or firmware. [Reference](<https://n64brew.dev/wiki/64DD>).
- `pif.boot.checksum` — IPL3 checksum of the first MiB against the header. **Console:** Scope-bounded: public format has a header integrity field for the first MiB of cartridge payload. Independent vectors cover the supported subset; the full boot-validation row is not established and protected boot-check completion is outside scope. The N64 lane owns ordinary header parsing and supported functional checks. The permitted console control only records whether a valid, already bootable test image reaches its ordinary payload entry and emits its own marker; it does not exercise invalid-input acceptance or protected validation, and cannot close this row. [Reference](<https://n64brew.dev/wiki/ROM_Header>).
- `pif.boot.reset` — Reset button, soft reset boot path. **Work:** The cartridge runner fixture sees one Pre-NMI and one warm reboot after release and the half-second minimum. It checks the reset-type word and that the re-entered CPU reads a retained RDRAM sentinel. 64DD reset is disabled. Measure a cartridge reset with SI read and write transfers queued across NMI: record Count, SI busy, MI IRQ, PIF RAM and the DMA destination before/after NMI, with an idle control. No current source settles whether the in-flight SI transaction completes or is canceled. [Reference](<https://ultra64.ca/files/documentation/online-manuals/man/n64man/os/osSetEventMesg.html>).
- `pif.rtc` — Cartridge RTC through the joybus. **Console:** Tests already cover Joybus stop/set/run and persisted stopped calendars; guest code commits writes immediately. Libdragon delays are compatibility margins, not timers measured on original cartridges. Need timestamped status/acknowledgment and old/new data visibility from control/calendar writes through restart on original RTC hardware, including closely spaced commands and a second rollover. [Reference](<https://raw.githubusercontent.com/DragonMinded/libdragon/trunk/src/rtc.c>).
- `pif.pad.mouse` — N64 Mouse. **Console:** Native and lifted Chromium/WASI SI fixtures cover ID 02 00 02, both buttons, signed relative motion, single consumption, capture beyond the canvas, outside release, and menu pause release; controller mode remains unaffected. Missing JAP NUS mouse traces for over-range positive and negative displacement followed by idle polls (saturate, wrap or carry), short replies and FF reset, and stop-to-reply latency. [Reference](<https://n64brew.dev/wiki/Joybus_Protocol#Mouse>).
- `pif.pad.keyboard` — Randnet keyboard. **Console:** Native ports 3 and 4 are selectable without changing defaults. Fixtures cover ID, matrix and rollover, Home, and the three poll LED latches; they do not drive physical keyboard LEDs. Need timed same-key sets pressed in opposite orders, overflow recovery, and actual LED output/reset transitions on the RND-001. [Reference](<https://sites.google.com/site/consoleprotocols/home/nintendo-joy-bus-documentation/n64-specific/randnet-keyboard>).
- `pif.pad.train` — Densha de Go! train controller. **Console:** The native input-to-Joybus test verifies 0x0F between settled brake values in both directions, with unchanged accelerator and zero stick bytes. The middle-quarter threshold is a virtual-trigger mapping, not physical contact timing. Need timestamped sweeps across brake detents and accelerator contacts in both directions, recording contact debounce duration and the 0x01 stop-to-reply latency. [Reference](<https://sites.google.com/site/consoleprotocols/home/nintendo-joy-bus-documentation/n64-specific/train-controller>).
- `pif.pad.vru` — Voice Recognition Unit. **Console:** Config-only native port 4 implements ID/reset, init, configuration, mode status and dictionary/mask frame acknowledgements; it does not recognize speech. Command 09 returns an injected record or stops with a named missing-source diagnostic. Need original JP/US captures for reset timing, dictionary-load and mask-application state transitions, and matched speech/no-match/noise sequences with exact result, status and timeout timing. [Reference](<https://n64brew.dev/wiki/Voice_Recognition_Unit>).
- `pif.pak.transfer` — Transfer Pak (Game Boy cartridge access). **Work:** PAL NUS-019 observations are covered for bank 00 at power-on, ignoring the low five address-check bits, and uniform full B000 blocks following the measured enable/disable sequence. The sequence is a transfer-level approximation, not elapsed-time evidence. MBC6 flash uses a shared Game Boy and Transfer Pak file; the SI test verifies reading that file through a real guest bus exchange. Public HuC1 cartridge registers do not establish an optical peer through an installed Transfer Pak. Measure B000 with variable delay and short replies before/after power and enable/disable, and compare additional mapper interop with an original Pak. [Reference](<https://raw.githubusercontent.com/joeldipops/TransferBoy/7c74c645c98fa8df8bd9e43f56e3c6b893cd8e59/docs/TransferPakReference.md>).
- `pif.pak.bio` — Bio Sensor. **Console:** Synthetic fixture verifies the virtual 60 BPM/200 ms waveform borrowed from ares; public reader corroborates interpreting byte 0 as 00 pulse/03 rest, not fixed waveform or repetition across all 32 bytes. Missing raw 0x8000 and 0xC000 replies plus CRC and stop latency across unplug, attached/no finger, finger contact and release, with pulse-edge timestamps against independent stimulus to determine width, idle/no-contact encoding and jitter. [Reference](<https://raw.githubusercontent.com/ares-emulator/ares/master/ares/n64/controller/gamepad/bio-sensor.cpp>).
- `save.sram-768k` — SRAM 768 Kbit (96 KiB, banked). **Console:** Three banks and 96 KiB save/reopen are synthetic; SaveTest's real-console runs use flashcarts and its bank transfers explicitly stay inside each 32 KiB bank. General PI goldens do not establish original Dezaemon 3D decoding. Missing original-board CPU halfword and PI read/write reply/latch/IRQ observations at the three ends (08007FFE, 08047FFE, 08087FFE), across each end into the hole, on a new strobe inside each hole and at 080C0000; use distinct in-bank sentinels to distinguish mirror from held bus. [Reference](<https://github.com/meeq/SaveTest-N64>).
- `save.flashram-id` — FlashRAM silicon ID (Macronix 29L1100 and the Matsushita ID). **Console:** Synthetic PI fixtures exercise all seven selectable ares ID responses, burst repetition and restart, and the Matsushita A17 latch. Measure the first and subsequent PI halfwords, burst restart at nonzero offsets, and A17 open-bus assertion/release and timing on identified original Macronix and Matsushita boards. Missing model-labelled raw E1 PI traces (4/8/16+ bytes, page restart, burst crossing A17 versus a fresh A17 strobe, and recovery command) with first-halfword/IRQ cycles and BSD2 timing settings. [Reference](<https://github.com/ares-emulator/ares/commit/5c6607fa9b5465df4e03f30d0fe534d1f31d6574>).

##### Registers

- `0x00000000` — RDRAM memory. **Console:** CPU-bus tests cover the 4/8 MiB aperture; a public console dump shows sparse word leakage, not its decoded source. On 4/8 MiB systems read and write mixed-width sentinels through cached, uncached and PI/SP DMA paths, repeating the sparse leak scan before/after moving one DeviceId and toggling a single address swap; identify which device/register responds per master. [Reference](<https://n64brew.dev/wiki/RDRAM_Interface?oldid=5302#Accesses_outside_of_mapped_RDRAM_chips>).
- `0x03F00004` — RDRAM_DeviceId. **Console:** Writable ID fields select chip registers with 2 MiB resolution; ordinary RAM still uses fixed mapping. Move one chip into an unused slot, then duplicate an ID; write distinct retained sentinels and log CPU/PI/SP values, latency and RI error bits for old/new/duplicate slots before restoring IDs. Coherent non-overlap mapping is documented software work, not evidence for collisions. [Reference](<https://n64brew.dev/wiki/RDRAM?oldid=5944#RDRAM_registers>).
- `0x03F00008` — RDRAM_Delay. **Console:** WriteDelay gates register writes and the boot repeat/rotate; data-transfer timing is not modeled. Sweep one Delay field at a time from the reset baseline through valid and reserved values, recording tagged CPU/PI register and RAM access/ACK latency, error bits, and repeat acceptance for different alignment and length. [Reference](<https://n64brew.dev/wiki/RDRAM?oldid=5944#RDRAM_registers>).
- `0x03F0000C` — RDRAM_Mode. **Console:** Writable fields and Enable-gated register enumeration are tested; automatic current calibration is not modeled. Read Mode and RAM sentinels at controlled offsets after switching manual-to-auto current on each revision, measuring settling and ACK/data validity; repeat disabled and powerdown cases with CPU and DMA. [Reference](<https://n64brew.dev/wiki/RDRAM?oldid=5944#RDRAM_registers>).
- `0x03F00010` — RDRAM_RefInterval. **Console:** Host fixture only proves arbitrary per-chip storage/broadcast; Base RDRAM public description calls the entire RefInterval field unknown and describes normal N64 refresh as explicit SetRR. Missing per-chip one-hot write/read mask and row-advance or measured refresh cadence with SetRE on/off and RI/VI explicit refresh isolated, to find whether any RefInterval setting is guest-observable on retail chips. [Reference](<https://n64brew.dev/wiki/RDRAM?wvprov=sticky-header#RDRAM_registers>).
- `0x03F00014` — RDRAM_RefRow. **Console:** Selected/broadcast writes retain the documented bank and row bits. With VI refresh disabled, read selected RefRow before and after isolated manual SetRR pulses with distinct bank/row sentinels across rollover; repeat with controlled VI HSYNC and compare progression. [Reference](<https://n64brew.dev/wiki/RDRAM?oldid=5944#RDRAM_registers>).
- `0x03F00018` — RDRAM_RasInterval. **Console:** Four public bit-reversed timing fields are identified; current latch is not an oracle for read behavior. NEC says write-only; N64brew says read/write. Write masked one-hot patterns, read against a known open-bus control, then measure same/other-bank row-switch timing for each field and value. [Reference](<https://datasheet.datasheetarchive.com/originals/library/Datasheet-048/DSA0080865.pdf>). [Reference](<https://n64brew.dev/wiki/RDRAM?oldid=5944#RDRAM_registers>).
- `0x03F0001C` — RDRAM_MinInterval. **Console:** Modeled MinInterval 3/7/1 is tested independently of writes to SpecFunc. Read each chip's minima, issue each SpecFunc command with periodic refresh disabled, and record tagged command-to-RefRow wake/ACK/error transitions and effects of command overlap. [Reference](<https://n64brew.dev/wiki/RDRAM?oldid=5944#RDRAM_registers>).
- `0x03F00020` — RDRAM_AddressSelect. **Console:** Selected and broadcast writes latch per-chip state; the documented swap is not applied on the ordinary RAM path. Layout says bits 17:16, prose says 16:15. One-hot-write/read bits 15 through 17, seed distinct addresses on each crossed row/chip boundary, and capture CPU/PI/SP data and RI status while controlling register-window selection. [Reference](<https://n64brew.dev/wiki/RDRAM?oldid=5944#RDRAM_registers>).
- `0x04040010` — SP_STATUS. **Console:** SP_STATUS already single-steps normal instructions and branch slots and models the documented stepped MFC0 PC value and suppressed MTC0 effect. Need phase-tagged traces of intended versus taken conditional branches under SSTEP, and bit-4 transitions under CPU/RSP DMEM/IMEM contention with DMA idle, active and queued. Public systemtest exercises ordinary halt control, not those cases; the wiki marks the IO_BUSY trigger unverified. [Reference](<https://n64brew.dev/wiki/Reality_Signal_Processor/Interface#SP_STATUS>).
- `0x04080000` — SP_PC. **Console:** SP_PC masks to aligned IMEM and invalidates the held pipeline; the lifted step test reads PC only after halt. For running accesses, need a CPU read sweep over known RSP instruction/pipeline phases and a separate running-write sweep reporting the next retired instruction, delay slot and pending writeback; documented garbage/misbehavior does not define those outputs. [Reference](<https://n64brew.dev/wiki/Reality_Signal_Processor/Interface#SP_PC>).
- `0x04200000` — DPS_TBIST. **Console:** DPS_TBIST is a zero/no-op at the pin. Wiki labels CHECK, GO, DONE and FAIL but leaves behavior undefined. ares' readback and latch writes (including DONE clear) are implementation evidence, not a completion oracle. Need console reset, CHECK/GO start and clear sequences with Count-stamped DONE/FAIL and before/after span data, idle and following a known workload. [Reference](<https://n64brew.dev/wiki/Reality_Display_Processor/Interface>).
- `0x04200004` — DPS_TEST_MODE. **Console:** DPS_TEST_MODE only latches bit 0. Need hardware readback across reset, enable/disable and known-width color-only and depth-enabled fills, sampled after safe idle and around completion, to resolve reported bits 7/2 and the four span counter fields; the wiki describes the counters tentatively and warns that enabling diagnostics while busy may hang. [Reference](<https://n64brew.dev/wiki/Reality_Display_Processor/Interface>).
- `0x0420000C` — DPS_BUFTEST_DATA. **Console:** DPS_BUFTEST_DATA implements the documented indexed, test-enabled idle access and 32/32/8/0-bit lane masks, but only for CPU-populated storage. Need all 128 indexed words after known color-plus-coverage, depth and texture loads, with address/width/alignment varied and a safe idle sampling point, to map hardware-produced data to lanes and establish retention/overwrite behavior. [Reference](<https://n64brew.dev/wiki/Reality_Display_Processor/Interface>).
- `0x04300000` — MI_MODE. **Work:** Aligned uncached scalar stores consume Repeat through the compiled path. Register tests cover simultaneous set/clear preserving each mode; the dirty-cache writeback test verifies repetition of the last eight bytes and one-shot consumption. A lifted WatchLo-enabled SW to a nonmatching KSEG1 address repeats and consumes the arm, matching the unguarded case; KSEG0 and disarmed controls do not consume it. Native fixtures reproduce the published uncached SB at byte offset 1 and SH at byte offset 2 duplicate-lane examples. Measure byte offsets 0–7 and aligned halfword offsets 0/2/4/6 with distinct operand and surrounding sentinels, varying count across a beat carry and checking arm/readback and unchanged bytes. Compare KSEG1 with cached/uncached TLB aliases and Upper/EBus individually/combined; isolate the potentially hanging armed-read probe with a restartable control. [Reference](<https://n64brew.dev/wiki/MIPS_Interface?oldid=5753>).
- `0x0440003C` — VI_STAGED_DATA. **Console:** [Accu64 2720](<https://github.com/rcombs/Accu64/blob/8494c4b19ebe995d5829306d9a86ee1c996bd817/docs/qualification/vi-replicate.md#staged-vi-writes>) reports the previous auxiliary byte after a 0,1,3 write; the fourth slot reads zero. Verify which staging bytes persist across group changes and mode transitions with independently tagged omitted lanes. Compare DMA-filled slots against raw and filtered pixels at each HSYNC, varying H start, format and the CPU commit offset. The published post-stop maps do not time the internal commit.
- `0x04700000` — RI_MODE. **Console:** STOP_R, STOP_T and OP_MODE latch with boot value 0x0E; serial transitions and clock-stop effects are not modeled. Measure first-response and recovery latency while toggling each clock-stop bit independently and transitioning among all four OP_MODE values; bracket the published reset threshold with Count-tagged reads and writes and record returned data and RI errors. [Reference](<https://n64brew.dev/wiki/RDRAM_Interface?oldid=5302>).
- `0x04700004` — RI_CONFIG. **Console:** RI_CONFIG stores the word and boots at AutoCC=1; neither this nor ares' word latch models selection of a manual versus generated RAC current. Need config readback and first reliable RDRAM register/RAM transaction after CURRENT_LOAD for manual CC extremes and AutoCC, across known board/RCP revisions and elapsed times; validate guest-visible effects rather than infer analog behavior from a latch. [Reference](<https://n64brew.dev/wiki/RDRAM_Interface>).
- `0x04700008` — RI_CURRENT_LOAD. **Console:** RI_CURRENT_LOAD marks loaded and returns 0x06 plus Ack, STOP_R and TSEL[0], matching ares' source and the wiki's tentative mixed readback. Need manual versus AutoCC load-to-stable transaction timings and readbacks while toggling Ack/STOP_R/TSEL[0], including whether bits 1/2 or higher bits ever differ. Existing host fixtures test mixed bits, not calibration. [Reference](<https://n64brew.dev/wiki/RDRAM_Interface>).
- `0x0470000C` — RI_SELECT. **Console:** Relift accepts RDRAM register reads and writes with boot selection 0x14 and Option Z (0x28); a host fixture checks per-chip access in both settings and rejection of 0x00. The public hardware report describes stability, not register read/write traces. Need Count/data/Ack captures for TSEL/RSEL values and transitions across register transactions, cached/uncached RAM and DMA; the published hardware report does not establish the full valid set or timing. [Reference](<https://n64brew.dev/wiki/RDRAM_Interface#RI_SELECT_configurations>).
- `0x04700010` — RI_REFRESH. **Console:** The RI_REFRESH boot value latches; refresh scheduling effects are not modeled. Toggle En and drive fixed VI HSYNC intervals, sweeping Opt, MultiBank and clean/dirty delay fields one at a time; record RefRow, RI valid/dirty and Count deltas for idle and competing transfers. [Reference](<https://n64brew.dev/wiki/RDRAM_Interface?oldid=5302>).
- `0x04700014` — RI_LATENCY. **Console:** RI_LATENCY is a latch in both Relift and ares; the public wiki's DMA-burst/overlap interpretation is explicitly speculative. Need readback/reset (including reported 0xF and ambiguous bit 4), PI/RSP DMA completion and burst size with VI contention and idle controls at each field value, to decide whether and how the register affects transactions. [Reference](<https://n64brew.dev/wiki/RDRAM_Interface>).
- `0x04700018` — RI_ERROR. **Console:** CPU-bus Over and MissingAck are sticky and write-clear; direct/DMA and post-desync NAck remain unmodeled. Tag outgoing CPU/PI/SP requests to a mapped Over-only address and an absent responder, then force row desynchronization and log first data, exception/interrupt outcome and joint Over/Ack/NAck bits per master. [Reference](<https://n64brew.dev/wiki/RDRAM_Interface?oldid=5302>).
- `0x0470001C` — RI_BANK_STATUS. **Console:** Write-any reset is tested; lifted uncached and PI prototypes remain held for measured overhead and missing masters. With known per-bank rows, interleave cached and uncached CPU, PI/SP and renderer traffic with controlled refresh; record valid/dirty after every event and first transaction/error after a forced desync. Do not land held tracking. [Reference](<https://n64brew.dev/wiki/RDRAM_Interface?oldid=5302#Bank_Status_Tracking>).
- `0x04800008` — SI_PIF_AD_WR4B. **Console:** The documented last-address/shared-data WR4B path and transient DMA_BUSY are present; the host fixture samples busy before and after an intentionally long advance. Need an existing post-boot SI trace measuring DMA_BUSY/IO_BUSY, DMA/PCH states, SI/MI IRQ edge and payload commit on WR4B, including contention with direct PIF and 64-byte operations. The short path reuses the ares-derived direct-write duration; this is not a measured WR4B duration. [Reference](<https://n64brew.dev/wiki/Serial_Interface>).
- `0x04800014` — SI_PIF_AD_RD4B. **Console:** Public documentation confirms that a write launches an RD4B and its result replaces the shared data latch; the host fixture matches. Need an existing post-boot trace for latch value while busy, completion cycles, DMA_BUSY/IO_BUSY and DMA/PCH states, SI/MI IRQ presence or absence, and behavior overlapping direct PIF and 64-byte operations. Pinned code borrows the direct-write duration and does not raise IRQ on short-read completion. [Reference](<https://n64brew.dev/wiki/Serial_Interface>).
- `0x1FC00000` — PIF ROM (IPL1 and IPL2). **Console:** The manual documents zero reads during normal runtime and relift matches; this whole row explicitly includes IPL1/IPL2, not just normal runtime. Keep the firmware/boot portion out of this audit's scope; no dump or lockout work. Compare aligned post-boot reads across the ordinary ROM address window and adjacent Joybus RAM against zero and a RAM sentinel on an already running console. Existing fixture verifies the documented post-boot zero, not firmware execution; this control does not acquire firmware. [Reference](<https://n64brew.dev/wiki/Serial_Interface#Mapped_PIF-ROM_and_PIF-RAM>).
- `0x1FC007FF:0x04` — PIF command: joybus flag bit 0x04. **Console:** SI DMA tests verify approximately 513 µs of added turnaround per executing channel, no addition for skipped TX, and flag retention on repeated reads. Need Count-stamped SI busy/IRQ and pin stop-to-reply timing for 0x04 clear/set, with one and multiple active channels, and a no-device control. [Reference](<https://n64brew.dev/wiki/PIF-NUS#Flag_bits_in_PIF_command>).
- `0x1FC007FF:0x08` — PIF command: joybus flag bit 0x08 and terminate boot. **Console:** The public post-boot table shows the ordinary stop/delay for this bit alone and stop suppression when combined with 0x04. That half is implementable as a separate post-boot flag with an existing wire trace for validation; the catalog bundles it with the boot-termination half, which is out of scope and cannot be closed by packet behavior. For the post-boot part only, capture SI_BUSY/IRQ and command-byte retention with 0x00, 0x04, 0x08 and 0x0C on one active channel and an idle control, recording stop-to-reply timing. That measures normal Joybus framing, not boot termination. Do not pursue lockout or firmware work. [Reference](<https://n64brew.dev/wiki/PIF-NUS#Flag_bits_in_PIF_command>).
- `joybus:0x02` — Read Controller Accessory. **Console:** The tested Transfer Pak path ignores the low five address-check bits and preserves the 32-byte payload and its data CRC; ordinary pak validation is unchanged. Need device-labeled absent, malformed and truncated replies and stop-to-first-reply timestamps during reset/settle, plus original mapper read interoperability. The virtual Bio Sensor is not a physical capture. [Reference](<https://n64brew.dev/wiki/Joybus_Protocol#0x02_-_Read_Controller_Accessory>).
- `joybus:0x03` — Write Controller Accessory. **Work:** Both valid and incorrect Transfer Pak address-check bits permit the tested bank write and preserve the data CRC; ordinary pak validation is unchanged. The shared MBC6 flash writer is tested with mapper byte strobes and SI readback; this does not establish a program/erase cycle through 32-byte Joybus writes. Need device-labeled short-write acknowledgement and side-effect order measured relative to console stop for each pak; the public approximate acknowledgement window is not that measurement. [Reference](<https://n64brew.dev/wiki/Joybus_Protocol#0x03_-_Write_Controller_Accessory>).
- `joybus:0x06` — Real-Time Clock Info. **Console:** SI tests verify RTC ID and independent battery (01), crystal (02), and stopped (80) bits together and separately. Fault states are injected, not physical detection. Capture a real cartridge without RTC to distinguish zero reply from timeout, plus fault/clear transitions on the RTC cartridge to establish latching and reply timing. [Reference](<https://n64brew.dev/wiki/Joybus_Protocol#0x06_-_Real-Time_Clock_Info>).
- `joybus:0x07` — Read RTC Block. **Console:** SI DMA verifies low-two-bit selector aliases, zero data and current status for block 3, and masked control readback. Need original-cartridge block 1 read/write/status vectors and observations of any calibration effects, not flashcart behavior. [Reference](<https://n64brew.dev/wiki/Joybus_Protocol#0x07_-_Read_Real-Time_Clock_Block>).
- `joybus:0x08` — Write RTC Block. **Console:** SI DMA verifies an aliased control write, each clock stop bit, and independent write protection for blocks 1 and 2. Need original Animal Forest traces for empty-block acknowledgement, time-to-stop/commit/restart, and calibration writes. Libdragon compatibility waits are not original-cartridge latencies. [Reference](<https://n64brew.dev/wiki/Joybus_Protocol#0x08_-_Write_Real-Time_Clock_Block>).
- `joybus:0x09` — Voice Recognition Unit (0x09 to 0x0D). **Console:** SI fixtures cover published command sizes 09–0D, dictionary/mask and configuration checksums, and byte-for-byte replay of one observed 36-byte result plus CRC. No result source stops rather than inventing recognition. Need original JP/US raw 09–0D results through init, dictionary rejection/load and mask application, including no usable speech, silence, noise, match and timeout, with stop-to-reply timing. [Reference](<https://raw.githubusercontent.com/supavgx/N64-Documentation/main/Peripherals/Voice%20recognition%20unit/vru_commands.txt>).
- `joybus:0x13` — Read Keypress (Randnet keyboard). **Console:** Existing SI fixtures cover matrix pairs, LEDs, Home and four-key rollover; the public command table confirms 2 TX/7 RX, and the keyboard page documents matrix positions, not physical order. Need an existing original keyboard capture with the same 2–3 keys pressed in opposite orders, four-key overflow and recovery, Home with a full packet, LED input, and stop-to-reply timing. Implementation sorts codes and zeros key slots on overflow; host fixtures do not verify either against the device. [Reference](<https://n64brew.dev/wiki/Joybus_Protocol#Command_List>).
- `joybus:0x13.gb` — Read GB (64GB cable). **Console:** Need an existing genuine endpoint trace for ID/reset and empty, ready, partial/error 0x13 reads, mapping the two request bytes, 32-byte data/padding, check byte and turnaround. N64brew lists the 3/33-byte guest shape and cites the Mario Artist emulator-side instrumentation, which injects scripted responses, not captured hardware replies. Do not route the 64GB Cable code as Randnet keyboard or ordinary Transfer Pak reads. [Reference](<https://n64brew.dev/wiki/Joybus_Protocol#0x13_-_Read_from_Game_Boy_Pak>).
- `joybus:0x14.gb` — Write GB (64GB cable). **Console:** Need an existing genuine endpoint trace for accepted and rejected 0x14 writes, addressing, 32-byte queueing or side effects, returned check byte, backpressure and turnaround. Guest-side Project64 instrumentation confirms 35/1 bytes but reuses a game-derived check byte and synthesizes endpoint replies. Public pak analogy is sufficient to specify a candidate interface, not actual device behavior. [Reference](<https://n64brew.dev/wiki/Joybus_Protocol#0x14_-_Write_to_Game_Boy_Pak>).

#### MBC6 flash in the standalone viewer

- The CLI-generated viewer has its own IndexedDB battery store, not the launcher origin's shared cartridge store. Flash changes are session-only in that viewer, which reports the existing cartridge save failure on a write attempt. The native Game Boy runner, Transfer Pak, and browser launcher use the separate shared payload.

#### TLB-mapped code discovery

- Supported subset: a constant indexed 4 KiB or 16 KiB mapping discovered within a function can nominate the target’s boot-backed 4 KiB RDRAM slice (aligned physical page base) for static compilation at its virtual PC. The runner checks the live translation and exact backing words before a lifted block executes; remapping never recompiles guest code at runtime.
- Missing: discovery through copies, PI DMA, arbitrary guest-built mappings and page sizes above 16 KiB. Page-crossing delay slots and load-delay timing across a computed mapped transfer are outside this proof. A mapped address with no lifted entry still stops at dispatch; this is not general instruction-fetch exception coverage.
- Where: `guests/n64/analyze/src/val.rs`, `guests/n64/analyze/src/analysis.rs`, `guests/n64/guest/src/frontend.rs`, `runtime/guests/n64/run/cpu.c`.
- Verify: `fixed_tlb_alias_executes_at_virtual_pc` checks the 4 KiB alias and an offset of 0x2000 in the odd 16 KiB half against a direct control, including the virtual link and return. On a console, compare CP0 Count deltas for otherwise identical mapped jumps with a delay-slot load and dependent versus independent first target instruction, with caches warm. The test does not measure those cycles; the stale-code and fault fixtures separate changed backing bytes, changed physical page, invalid entry and ASID mismatch.

### Nintendo DS (`nds`)

#### Wireless communication (large; needs hardware for timing)

- Missing: peer traffic and measured radio timing. Original DS has a local offline MAC, baseband, transmit completion and interrupt model. DSi SDIO enumerates offline with a limited mailbox model; it does not run radio firmware or exchange packets.
- Why: local register access and enumeration do not implement association, retries or packet exchange.
- Where: `runtime/guests/nds/wifi.c` and `runtime/guests/nds/sdio.c`.
- Read first: GBATEK's DS wireless and DSi SDIO sections; agree on a transport before adding peers.
- DSi `wifi.mac` uses the guest-visible SPI calibration address at offset `0x36` when the offline model builds a WMI Ready event. A later SPI write does not change an already queued event; a new event after SDIO reset reads the current bytes. GBATEK documents the boot-time EEPROM/flash agreement, not the physical radio's behavior after a live SPI rewrite. The EEPROM interface and live rewrite behavior are not modeled as hardware observations.
- `wifi.wmi.ready`: the offline model sends Ready and a channel-list reply. It also echoes the documented WMIX heartbeat challenge; it does not implement the observable startup effects of the error-event mask, debug-log configuration, or heartbeat timeout. Use [Calico's `ar6kWmiStartup`](https://github.com/devkitPro/calico/blob/master/source/dev/ar6k/ar6k_wmi.c) and GBATEK's WMI command/event definitions to check that the commands change behavior rather than just return success.
- `wifi.htc`: bootstrap and basic service negotiation work offline. The remaining observations are when and how credits return after queued frames drain, whether failed or repeated service connections consume or release endpoint state, and how reset/reconnect restores endpoint and credit state. Compare the [Calico HTC client](https://github.com/devkitPro/calico/blob/master/source/dev/ar6k/ar6k_htc.c) with an independent AR6002 trace; a connect-reply packet alone cannot settle those cases.
- Verify: compare register and IRQ timing with an authored console test; add a reproducible two-peer exchange for transport changes.

#### DSi and DS follow-up evidence by row

These are diagnostic candidates, not requests to run on a console or claims of whole coverage. A retail diagnostic must save a checked result after each group, use a bounded timeout, preserve volatile state, and write only its result file on removable SD. No NAND or eMMC writes, persistent settings changes, radio transmission, firmware or protected reads.

**Not safely measurable in a ROM: passive TMIO group**

- Keep `sdmmc.reg.fixed` and the passive snapshots for `sdmmc.reg.cmd`, `sdmmc.reg.irqstatus`, `sdmmc.reg.clk`, `sdmmc.reg.option`, `sdmmc.reg.error`, `sdmmc.reg.irq32`, `sdmmc.reg.wrprotect`, `sdmmc.irq`, and `sdmmc.scfg` out of every ROM. The available adapter does not prove radio-off while TMIO1 remains accessible. ARM9 can time out and discard results but cannot recover an ARM7 stalled in an MMIO load. A host mock pass does not settle either prerequisite.

**Bounded retail observation only**

- `scfg.clk.arm9`: Bound matched ITCM clock-switch brackets; isolated switch cost and external bus timings remain; follow-up owner already has the C1 controls.
- `memory.ram.control`, `memory.boot.ram`: Read only allowlisted alias equality/boot words, no identifiers. Full control effects and early loader write order remain.
- `irq.ie.extended.arm9`: Compare one safely owned extended source gate, IF and delivery; other sources and pending ordering remain.
- `i2c.camera.init`, `i2c.camera.sysctl`, `i2c.camera.xdma`, `i2c.camera.core`, `i2c.camera.soc1`, `i2c.camera.soc2`, `i2c.camera.mcu`, `i2c.camera.standby`, `camera.mcnt`, `camera.cnt.error`, `camera.cnt.flush`, `camera.cnt.trim`, `camera.trim.sofs`, `camera.trim.eofs`, `camera.irq`, `camera.sensor.inner`, `camera.sensor.outer`: Only after certifying both sensors and exact volatile restore: use internal pattern, never frame images; record first ACK/PLL/standby and line/trim/FIFO/error/IRQ events. Full register maps, alternate sensor variants and unmeasured transitions remain.
- `sdmmc.reg.cmd`, `sdmmc.reg.irqstatus`, `sdmmc.reg.clk`, `sdmmc.reg.option`, `sdmmc.reg.error`, `sdmmc.reg.fifo16`, `sdmmc.reg.reset`, `sdmmc.reg.fifo32`, `sdmmc.reg.irq32`, `sdmmc.ndma`, `sdmmc.irq`, `sdmmc.scfg`: On independently booted disposable authored removable media, use read-only transfers and an owned idle controller. Sample both FIFO widths, one/two blocks, response/NTDT mismatches, clock, reset and IRQ/DRQ edges. No verification of forced bad CRC/end bits, write-side FIFO or arbitrary active reset/restart.
- `sdmmc.reg.wrprotect`: Passive ARM7 48F6 bit 0 with removable SD absent/present and already-selected port recorded; no port selection write. Other port and an electrically asserted protection pad remain.
- `wifi.sdio.host`, `wifi.sdio.irq`, `wifi.sdio.ndma`, `wifi.sdio.cmd52`, `wifi.sdio.cmd53`, `wifi.mbox`, `arm7:0x04004A00`: Only passive pre-enumeration/known idle readbacks if radio-off is independently established. Credit/reconnect, payload transfers, active IRQ/NDMA and observable WMI setup effects remain.
- `wifi.nds.mode`, `wifi.nds.disable`: Record passive boot-profile mode/gate readback without enabling Wi-Fi. Changeover on active clocks and guest-visible effects remain.
- `consoleid.flag`: Read the documented flag bits only, no adjacent identity words. Early non-ready behavior and source of transition remain.
- `bios.swi.changed`: Use authored data only for GetPitchTable and independently owned IE2 wait sources. ARM9 wake controls and all mode/edge combinations remain; require per-call recoverable timeout.
- `cartridge.hdr.ntrarea`, `cartridge.mbk.apply`, `cartridge.access.apply`, `modes.switch`, `modes.dsmode.visible`, `modes.ram.restrict`: Compare allowlisted snapshots from matched TWL/NTR launch profiles only. The pre-entry loader ordering, denied permissions, boundary-load behavior and unsafe mode transitions remain.

**Other equipment or an independent oracle (40 deferred rows)**

| Rows | Required evidence |
| --- | --- |
| `scfg.mc.swap`, `irq.ie.cardchange9`, `irq.ie.bit26`, `cartridge.slot.insert`, `arm9:0x040021A0`, `arm9:0x040021A4`, `arm7:0x040021A0`, `arm7:0x040021A4` | Inert Slot-1 fixture with independent insertion, route and IRQ controls. |
| `i2c.camera.alt` | Known alternate-sensor board with verified volatile state ownership. |
| `i2c.camera.xdma`, `i2c.camera.standby`, `camera.mcnt`, `camera.cnt.error`, `camera.cnt.flush`, `camera.cnt.trim`, `camera.trim.sofs`, `camera.trim.eofs`, `camera.irq`, `camera.sensor.inner`, `camera.sensor.outer` | Audited sensor fixture: internal pattern only, complete volatile-state restore, independent FIFO and timing observations. |
| `sdmmc.reg.portselect`, `sdmmc.reg.cardirq`, `sdmmc.reg.extirq`, `sdmmc.card.insert`, `sdmmc.card.writeprotect`, `sdmmc.reg.reset` | Separate boot and report transport, independent card and protection signals, and disposable media for reset tests. |
| `wifi.wmi.scan`, `wifi.wmi.connect`, `wifi.wmi.data`, `wifi.wmi.misc`, `wifi.led` | Independent controlled peer, public trace, or equivalent device oracle; no retail radio traffic in the probe. |
| `dsiware.nand.titlelist` | Independent clear launcher policy and a synthetic installed-title fixture. |
| `r3d.underflow`, `swi.arm7.0x1D`, `arm9:0x04000070`, `arm7:0x04000120`, `arm7:0x04000128`, `arm7:0x04000134` | Independently booted original DS/Lite with a timing, display, or serial peer as appropriate. |
| `arm7:0x04800000`, `arm7:0x04808000` | Original DS/Lite or verified NTR profile with radio disabled and measured wait states. |

**Not safe with the authorized fixture (13 deferred rows)**

| Rows | Why excluded from the fixture |
| --- | --- |
| `sdmmc.cmd.special` | Whole row includes protected commands and operations beyond the read-only fixture. |
| `sdmmc.emmc.layout`, `sdmmc.bootloader` | No internal storage or bootloader reads, writes, or dumps. |
| `wifi.bmi`, `wifi.firmware`, `wifi.board` | No radio firmware or calibration extraction, commands that upload code, or radio initialization. |
| `consoleid.emmc`, `consoleid.serial`, `bios.boot.error`, `cartridge.twl.rom` | No raw console identifiers, protected ROM or firmware reads, or unreviewed failure boot path. |
| `dsiware.system`, `dsiware.warmboot`, `modes.dsmode.powerbutton` | No system settings or NAND alteration, and no unreviewed warm boot or reset path. |

**Relift software or UI prerequisite**

These rows remain open until a running guest reaches every documented behavior. No additional retail ROM measurements are scheduled by this list.

| Row | What would settle it |
| --- | --- |
| `sdmmc.reg.fifo16` | On a separately approved probe with exclusive TMIO0 ownership, a two-block read from authored removable media could show halfword order, RXRDY, and read-side bank turnover while the prior block is still pending. It cannot show TXRQ, write-bank preload, or write-side backpressure. No passive FIFO reads; a read consumes data. |
| `sdmmc.reg.fifo32` | The same external-card read could show word order, FIFO32 full/empty and block-count changes across the bank boundary. It cannot show write staging, preload, or write-side timing. Do not run against the report card while it is mounted. |
| `sdmmc.ndma` | A separately approved external-card read into owned RAM could show mode-08h receive requests and rearming across two blocks, with RAM guards and byte-exact payloads. This requires actively arming DMA and cannot measure the transmit request cadence. Passive reads do not show a request edge. |
| `sdmmc.card.regs` | The external SD status lifetimes follow [SD Physical Layer Simplified Specification v2.00](https://users.ece.utexas.edu/~valvano/EE345M/SD_Physical_Layer_Spec.pdf) §4.10.1, Table 4-35. A lifted program checks guest-visible MMC OCR, CID, CSD, RCA and CSR for the [synthetic profile](docs/coverage/nds/mmc-profile.md), not retail identity, capacity or undocumented status behavior. |
| `sdmmc.emmc` | The [synthetic profile](docs/coverage/nds/mmc-profile.md) supplies MMC identification, byte-addressed transfer and switch replies. The proof does not establish physical one-/four-bit signaling, the byte/sector boundary on retail hardware, or real readiness and busy durations. No internal-storage probe is proposed. |
| `sdmmc.emmc.extcsd` | CMD8 supplies a 512-byte [synthetic revision-2 payload](docs/coverage/nds/mmc-profile.md) when TMIO is configured to receive it; byte 182 is defined as reserved zero by that profile, not by GBATEK. It uses ERASED_MEM_CONT at 180 and write-only BUS_WIDTH at 183; [newer Linux definitions](https://github.com/torvalds/linux/blob/master/include/linux/mmc/mmc.h) use 181 and describe 183 as readable/writable. Synthetic CMD6 effects and reset do not establish a retail reset image or later revision behavior. |
| `wifi.sdio.irq` | Independent Data1 and controller IRQ ordering, current state, masking and coincident line transitions; passive readback cannot produce a test event. |
| `wifi.sdio.ndma` | Independent mode-09h request cadence and rearming across finite/zero-count byte and block transfers, with exact payload. |
| `wifi.mbox` | Independent mailbox framing, padding, lookahead, alternate mailbox and overrun/underrun lifetimes, not only synthetic MBOX0 boot traffic. |
| `wifi.htc` | Device-side endpoint allocation and release, credit return across queued frames, and reset/reconnect behavior independently of the host client. |
| `wifi.wmi.ready` | Device-side startup effects remain unverified: on stock AR6002, compare which error events are emitted before and after changing the error mask, which debug records are emitted after changing the debug mask, and what event or loss of responsiveness follows silence across the configured heartbeat deadline. The offline model echoes cookie/source for WMIX `002Eh:2008h` → `1010h:3007h` only; it does not model heartbeat timer reload or expiry. |
| `wifi.net.host` | Linux desktop only; Windows, macOS, Android and WASI refuse `--wifi-local`. Port the opt-in transport and prove bidirectional lifted guest frames, disabled-by-default behavior, and rejection of malformed or foreign frames on the remaining hosts. No physical radio is required. |
| `i2c.camera.init` | Compare the [GBATEK wake and PLL sequence](https://problemkaputt.de/gbatek-dsi-aptina-camera-initialization.htm) on both sensors: timestamp reset release, `0018h.14` and `301Ah.2` changing to awake, `0014h.15` PLL lock, and the first valid internal-pattern frame after refresh. The public HTC driver polls completion but does not give DSi transition timing. Measure only with independently verified exclusive sensor ownership and a complete volatile restore procedure. |
| `i2c.camera.sysctl` | With the same sensor and frame geometry, compare a baseline clock with a verified alternate `0010h`/`0012h` divider pair. Record `0014h.15` across bypass/lock and frame cadence before/after the change. Separate `001Ah` and `001Ch` reset effects by reading downstream CORE and MCU state before/after; register echo alone cannot establish clock or reset propagation. |
| `i2c.camera.core` | Compare a nonuniform internal pattern with `3040h` mirror, flip and binning toggled one at a time. Record first/last output words, dimensions and line cadence; change a grouped geometry configuration while held and record the first frame using it after release. Compare analog and digital gain at a stable bounded uniform input separately, without collecting images. |
| `i2c.camera.soc1` | Measure the first words of the `3290h` walking-ones pattern at each documented width, then hold the source constant and vary the `3210h` pipeline gates and `327Ah`–`3280h` black-level fields individually. Record exact output words and decimated dimensions; distinguish a bypassed block from a change staged for the next frame. |
| `i2c.camera.soc2` | Sample `3402h` standby/idle/ready before, during and after the `3400h` request while observing stream availability. Use a bounded controlled input or an internal pattern verified to pass through the affected stage: compare AE response over consecutive frames and compare a flat versus non-flat `3604h`–`363Fh` gamma curve at two distinguishable input levels. Record aggregate values, not images. |
| `i2c.camera.mcu` | Stage a distinguishable size and pattern for each context. Trace `A103h` command and `A104h` state around context switch, refresh-mode and refresh, then record the first frame whose dimensions and pattern change. Compare a no-refresh control to distinguish raw XDMA write visibility from active context; a command clearing by itself does not prove a latch. |
| `camera.source.host` | Approved mockup before visible settings, then opt-in capture source and portable guest-visible fixture. |
| `dsiware.nand.layout` | Public policy for clear extracted content and data selection and save persistence across title classes; no console NAND access. |
| `dsiware.shared2` | Authoritative clear SD path, mount, permission and size rules with an authored caller, without system-file modifications. |

The separate `dsiware.tmd` row remains partial: clear boot-content selection does not prove the retail launcher acceptance rules, and [GBATEK DSi-specific public layout](https://problemkaputt.de/gbatek-dsi-sd-mmc-dsiware-tickets-and-title-metadata.htm) leaves title-version byte order tentative. No signature or key work is proposed.

##### V8 console observations (2026-12-29)

One DSi launch of ROM SHA-256 `a1a2cfb147477f029ebcbf1effe961b65416c42a7f2188f536a2881728bacfb8`; journal SHA-256 `4157eee94bb58a7edc0f6249d8c48f7e4531ada60ffc5d8b9c01db0bd10ea09f`. The journal stops with the original `R` and has no `done` record. None of these observations completes a coverage row.

- `ndma.gcnt.cycles`, `ndma.block.timing`: With `SCFG_CLK=0081h` before and after, round-robin `800B0000h`, two immediate 256-word copies, physical block size one and interval zero, both buffers matched. First/last sampled completion was 72/160 Timer2 /64 ticks (CH1/CH0). Restoring saved `NDMAGCNT=80060000h` read back `800B0000h` immediately, then `80060000h` at the single +256 Timer2-tick read, with idle channels and no intervening GCNT write. This explains the v8 immediate-readback failure and is compatible with v7's same immediate mismatch. The minimum delay, activation versus readback timing, bus stalls, and scope across settings remain unknown; +256 is not a latency constant.
- `scfg.clk.cam`: ARM9 C-entry (after SDK startup) and later `SCFG_CLK` were both `0081h`; same-ROM Relift read `0085h` both times. This observes bit 2, not reset state, the loader's writes, or camera clock behavior.
- `i2c.bptwl.version`, `i2c.bptwl.status`, `i2c.bptwl.battery`, `i2c.bus.data`: Registers `00h/01h/02h/20h` returned `BBh/00h/00h/0Bh`; Relift `33h/00h/50h/0Fh`. [GBATEK lists BBh or B7h as DSi XL version bytes](https://problemkaputt.de/gbatek-dsi-i2c-device-4ah-bptwl-chip.htm) and defines the battery level/charging fields. One profile does not establish status meaning, battery evolution, or a new default.
- `i2c.bus.cnt.ack`, `i2c.bus.cnt.busy`, `i2c.bus.delay`: First control reads for address/index/repeated-start/read were `92h/90h/92h/A0h` versus `82h/80h/82h/A0h` in the unmodified Relift baseline; settled reads agreed at `12h/10h/12h/20h`. Console phase windows were 30/29/29/30 ARM7 ticks including the conservative wait. Exact byte completion and device-specific delays are not known.
- `tsc.page0.pll`, `tsc.page0.pins`, `tsc.page0.dacadc`, `tsc.page3.touch`: This launch left `0:04h=03h`, `0:33h=34h`, `0:3Ch=19h`, and `3:03h=8Bh`; Relift gave `00h/00h/01h/00h`. The sampled format, AGC and analog bytes were zero on both. These are post-launch register samples, not reset values or independently measured PLL, pin, converter, or scan behavior.
- `tsc.touch.pen`, `tsc.pagefc.buffer`, `tsc.touch.xy`: `3:09h` returned `40h/80h/40h` for idle/held/released, agreeing with Relift's status encoding. No pen interrupt was measured; both FIFO arms returned guard 9 at mode `8Bh`, so no FIFO or coordinate values were recorded.
- `gpio.datain`, `gpio.headphone`: Both records are guard 19. The user skipped the first prompt once because nothing was plugged in; the ROM then suppressed the dependent second prompt. No register sample exists, even for the unplugged state.

#### Microphone capture and codec behavior (medium; needs hardware for parity)

- Missing: native DSi runs can opt in to mono SDL microphone PCM, routed through the codec's power, mute and digital-gain controls. The original DS SPI auxiliary path, non-SDL capture, and measured analog gain and settling remain open.
- Why: feeding a synthetic waveform through the DSi FIFO does not prove original DS ADC behavior or the physical codec's response.
- Where: `runtime/guests/nds/spi.c`, `runtime/guests/nds/mic.c`, `runtime/guests/nds/tsc_dsi.c` and the host audio input layer.
- Read first: GBATEK's touch controller and DSi codec sections.
- Verify: compare scripted ADC width, sample timing, gain and disabled behavior with the existing DSi fixtures. On hardware measure the same waveform with the input gate changed at a known time.

#### DSi device compatibility and timing (large, needs hardware)

- BPTWL uses wire bytes `0x4A` (write) and `0x4B` (read), not `0x94`/`0x95`, as documented in [GBATEK](https://problemkaputt.de/gbatek.htm#dsii2cdevice4ahbptwlchip) and used by [Calico](https://github.com/devkitPro/calico/blob/master/source/nds/arm7/i2c.twl.c#L66-L79). The v3 console journal recorded an ACK for the write address, the index byte, and the repeated-start read address. It halted during cleanup and recorded no version value. Emulator tests check the indexed read and absent-address rejection; those do not establish the physical byte timing or results for the other devices.
- `i2c.bus.devices` (A0h/E0h): On independently identified Aptina MT9V113-pair and alternate-sensor-pair DSi boards, record the ninth-clock ACK/NAK separately for the ARM7 bus write-address bytes `A0h` and `E0h` in `START → address → STOP` transactions. Use exclusive idle-bus ownership and verify a controller STOP that sends no additional byte on the wire before running the probe; if that cannot be proved, use only a passive bus trace of stock camera initialization. Report the board/sensor identifiers, raw address ACK bits, timeout versus NAK, and `78h`/`7Ah` controls. Do not send a register index, `C1h` configuration payload, or read/write private storage. ACK/NAK identifies presence, not register behavior.
- `i2c.bus.cnt.ack`: The v7 console returned `15h` after the no-data STOP and `50h` after restoring IRQ enable; the earlier model returned `15h` then `00h`. The probe restores only the IRQ bit it observed at entry, so `40h` versus `00h` in bit 6 is initial state, not a command-write mismatch. Relift now retains bit 4 for a transmit-direction idle control write. The probe did not establish the boot IRQ state or exact busy/byte timing.
- `scfg.clk.cam`: The one v7 console run read ARM9 `SCFG_CLK=0081h`; Relift read `0085h`. The only difference is bit 2, the camera interface clock; both have the fast ARM9 clock and shared RAM clock. Relift seeds `0084h` from the GBATEK launcher observation (`runtime/guests/nds/scfg.c:13–15,23,92,211`). The probe instructions ask for one launch in DSi mode from a ROM copied to removable SD; neither the instructions nor the journal identify the loader or its pre-entry writes. Take a first-instruction `SCFG_CLK` read from a DSi Menu launch and through the same loader; keep this for a later combined probe, not a new run by itself.
- `wifi.nds.disable`, `wifi.nds.mode`: `arm7.c:7–16` requires POWCNT2 bit 1 already on before sampling the Wi-Fi MMIO. Both runs read `0001h` and did not touch the block. Need an authorized, independently verified clock-on/owned radio state and passive MMIO before any mode claim; no credential, network association or active transmission.
- `tsc.pagefc.buffer`, `tsc.page3.touch`, `tsc.touch.pen`: `codec.c:150–163` rejected physical page 03h register 03h=`8Bh` (masked field `08h`); no FIFO read followed. Establish a safe known conversion/pen precondition and bounded SPI page restoration before qualifying a FIFO capture. At fixed presses, a controlled move, and release, record all 20 bytes and timestamps in each uninterrupted FCh burst, along with page 3 flags immediately before and after. Compare sample cadence, release flag encodings, and change-bit clearing with conversion enabled and stopped. Relift verifies coherent MSB/LSB pairs with scripted motion only; the allowed idle conversion setting is not a measured hardware reset default.
- `dsp.mmio.btdmp`, `dsp.mmio.hpi`: `dsp_fifo.c:21–27` returned guard reason 2 on both runs (clock bit 1 clear and reset read zero). The shipped v7 guard is read-only even if the precondition were met. A later combined ROM would need audited ownership, explicit safe clock/reset/HPI setup and restoration, and a source-authored bounded transfer, not merely a different guard return.

- `tsc.pagefc.buffer`, `tsc.touch.pen` change flag: in a separate controlled arm, finish a press and release between two uninterrupted FCh reads. Timestamp both physical edges against the first and second MSBs read after release; repeat at several tap durations with conversions running and with the verified stop/hold state. Record whether bit 15 is latched, which byte clears it, and the shortest detected tap. The offline regression only proves retention for scripted input delivered to the runtime.

- Missing: measured timing and reset effects for DSi device behavior. The runtime boots DSi-mode code and models extended memory, NDMA, storage, camera and other devices. Bus stalls, clock transitions, slot IRQ edges, camera FIFO and trim timing, and DSP host-port timing remain incomplete. The DSi runs recognized, ahead-of-time lifted Teak uploads. Serial master transfers model completion and overrun, but there is no SIO peer or RX readback, and the TX payload is not stored.
- DSP AHBM: Relift carries out bursts across a 1 KiB boundary as one burst; libteak avoids crossings, and the DSi's behavior on a violation is unknown.
- `sdmmc.cmd.special`, `sdmmc.reg.cmd`, `sdmmc.emmc`: the synthetic MMC profile supports CMD23-counted CMD18/CMD25. On an independently owned controller and expendable media, record CMD23/R1, CMD18/CMD25, FIFO-ready and IRQ/DRQ transitions, DAT0 and card state before/after the last block. Compare equal card/host counts and both count mismatches, controller auto-stop enabled/disabled, and explicit CMD12; verify zero-count and reset behavior separately. No physical result or timing is claimed.
- `sdmmc.cmd.general`: CMD7 select is R1b. GBATEK documents optional DAT0 busy, depending on the prior state, but no duration for the DSi media. The model distinguishes the response type and state change without adding an artificial busy pulse. Physical busy assertion and release remain unmeasured.
- `ndma.block.timing`, `ndma.gcnt.cycles`: [GBATEK NDMAGCNT](https://problemkaputt.de/gbatek-dsi-new-dma-ndma.htm) specifies Cycle Selection but not a per-block pause or write latency. On DSi, probe v7 (ROM SHA-256 `c3fd16fdba59240c55dd5bc1fb476f50a1dad306716625f49bdc572ab31bd509`) read `NDMAGCNT=800B0000h` and `SCFG_CLK=0081h`: two immediate 256-word copies, block size one, interval zero, verified both copies and observed CH1 already complete at the first Timer2 /64 sample (72 ticks), then CH0 at 159 ticks. This rules out a fixed 1024-bus-cycle pause per word, not all contention effects. Measure the same copies while the CPU accesses the bus. While idle, the probe attempted to restore `80060000h` and immediately read `800B0000h`; a second read after a bounded delay would separate delayed visibility from a write not taking effect in that window. The sample does not establish power-off or cold-start behavior.
- DSP DMA: The synchronous engine merges coincident dimension ends into one interrupt; exact console pulse counts are unverified.
- Why: a successful DSi-mode boot does not verify peripherals or interrupt ordering.
- Where: `guests/nds/`, `runtime/guests/nds/{scfg,ndma,sdmmc,camera,dsp}.c` and their tests.
- Read first: the DSi section of GBATEK and `docs/coverage/nds/notes.tsv`.
- Verify: isolate one register or event sequence, log ticks and IRQ edges on a DSi, and keep the DS compatibility controls in the synthetic fixture.

##### BPTWL readback measurements still needed

The v7 readback is one launch snapshot, not a power-on image. All 15 indexed reads on the console and in Relift had the same four control samples (`12h,10h,12h,20h`) and no-data STOP result (`15h`). The snapshot does not close any of the following rows.

| Coverage rows | Observation and missing measurement |
|---|---|
| `i2c.bptwl.version` | Register `00h` was `BBh` on the console and `33h` in Relift. [GBATEK](https://problemkaputt.de/gbatek-dsi-i2c-device-4ah-bptwl-chip.htm) identifies `BBh`/`B7h` with DSi XL BP UTL-1 and `33h` with DSi BPTWL. Identify the launch hardware independently and bracket individual transfers on both chip variants; a version byte alone does not establish timing or determine which model the runtime should select. |
| `i2c.bptwl.status` | Registers `01h`/`02h` were `00h`/`00h` versus `00h`/`50h`. Observe both read-only status registers at a defined initial state and after an identified state change on each variant. Repeated reads without a state change help distinguish a stable value from a read side effect. |
| `i2c.bptwl.battery` | Register `20h` was `0Bh` versus `0Fh`. Compare steady readings against the stock battery display, while charging and unplugged, and around a charger transition; do not infer a power-on register value from battery charge. |
| `i2c.bptwl.wifiled` | Register `30h` was `13h` versus `00h`. Observe register readback, visible LED state and SDIO enable independently across known stock state changes, with no active radio transmission or probe writes. This does not establish either a default or timing. |
| `i2c.bptwl.reset`, `i2c.bptwl.camled`, `i2c.bptwl.powerled` | `11h`, `31h`, `63h` were all zero on both runs. Observe stock warm reset and LED transitions with before/after reads, visible outcomes and elapsed time; the zero samples do not measure write effects. |
| `i2c.bptwl.bootflag` | `70h` and `72h`–`76h` were zero in both runs; `71h` was `01h` versus `00h`. Compare readback across identified cold and warm launches without writing the flags. One set bit does not establish its purpose, write mask or persistence. |
| `i2c.bus.data`, `i2c.bus.cnt.busy`, `i2c.bus.delay` | Each five-command transaction took 150–151 console ARM7 timer ticks versus 148–149 in Relift. The total includes four transfers, STOP and fixed software waits. Time each BUSY-assert/clear window separately and record the DATA sample before and after completion, including both the BPTWL and a verified ordinary device as controls. |

##### DSi sound and Teak measurements still needed

These are proposed comparisons, not console results. Use an authored program, bounded waits and independently verified ownership of the DSP and its memory. Block reset and core reset are distinct. A clock or reset snapshot alone does not establish ownership. If setup fails, report the skipped measurement rather than treating zero as a sample.

Before testing `dsp.memory.program` or `dsp.memory.data`, the missing evidence is a loader handoff that reserves every WRAM-B/C slot to be remapped and excludes both CPUs’ other users and DMA for the entire test. MBK2–5 and MBK9 show assignments and write protection, not ownership. Neither CPU’s window map nor an idle DMA sample proves that a slot is disposable. Even a backup can require changing the mapping first.

For `dsp.reset` and `dsp.mmio.hpi`, establish that the core stays in reset while the interface becomes accessible. Reading PCFG after releasing block reset cannot prove that earlier state. A reply or FIFO read can consume data. Without a known idle starting state and a way to verify restoration of the banks, mappings, clock, reset and pending events, skip the active test. A software timeout cannot undo a stalled bus access.

| Coverage rows | What to compare on a DSi |
|---|---|
| `dsp.reset`, `dsp.pcfg`, `arm9:0x04004308` | Record PCFG and PSTS across block reset, core reset and clock changes. Check when each FIFO and pending mailbox flag clears. |
| `dsp.pdata`, `arm9:0x04004300`, `dsp.mmio.hpi` | Time single and burst transfers in both directions. Record address advancement, FIFO thresholds and interrupt edges with and without auto-increment. |
| `dsp.pdata`, `arm9:0x04004300`, `dsp.pcfg`, `arm9:0x04004308`, `dsp.memory.data`, `dsp.mmio.hpi` | Write 1,000 distinct tagged words to data addresses 1000h–13E7h with auto-increment. Record write-end PSTS. Read back in free-read mode, clear RSTART and count residual ready words up to a fixed limit. Report a still-ready FIFO separately from a completed drain. Record mismatches and separate write and read tick counts, including the tick rate and whether drain time is included. |
| `dsp.mmio.hpi`, `dsp.psts`, `arm9:0x0400430C` | After each CMD0–2 write, record PSTS, PSEM and SEM in that order. For each matching reply, repeat the triplet twice before and twice after reading REP to separate unread polarity from read side effects. |
| `dsp.pclear`, `arm9:0x04004318` | With SEM at 2, record PSTS, PSEM and SEM before writing 2 to PCLEAR, on the first readback and again after a measured delay. Record the delay. A zero PSEM cannot show whether a nonzero host bit survives. |
| `dsp.pclear`, `arm9:0x04004318` | With interrupts masked, seed PSEM and SEM with 5 and 3. Record both before and after each PCLEAR mask (1 then 2) to identify which side clears. |
| `dsp.memory.program`, `dsp.memory.data` | Use distinct sentinels to check duplicate-slot read priority, write broadcast, unmapped slots and high address bits in WRAM-B/C. Identical zero-filled upload tails need loader provenance, not a timing measurement. |
| `dsp.cpu` | Compare saved PC, stack, interrupt enable and return markers at a trap. Check delayed returns and DVM transfers separately against known register and memory states. |
| `dsp.mmio.timer`, `dsp.mmio.jam` | Compare both counters and output edges under divider changes, short reloads, chaining and GLUE routing. Check breakpoint frames, watchdog kicks and expiry separately under independent reset supervision. Trace JAM state without touching the crash port. |
| `dsp.mmio.icu`, `dsp.mmio.pmu` | Compare simultaneous and staggered requests, winner, acknowledgement and reassertion. Time wake and first instruction after clock gating with a timer, an interrupt and an external event. |
| `dsp.mmio.ocem`, `dsp.mmio.cru` | Compare PC and extension-word matches, duplicate matches, trace readback, replacement and trap entry using distinguishable target markers. |
| `dsp.mmio.miu` | Compare access latency and aliasing for two pages and wait settings. Check download and protection behavior on scratch memory. |
| `dsp.mmio.dma`, `dsp.mmio.ahbm` | Compare single and coincident dimension ends, repeat and resume order, and interrupt counts. Trace burst addresses and beat timing on either side of a 1 KiB boundary. |
| `dsp.mmio.sio` | With a known peer, compare TX and RX words, clock edges, busy and overrun for successive short and full transfers in both clock modes. |
| `dsp.mmio.btdmp` | GBATEK and [Teakra](https://github.com/wwylele/teakra/blob/3d697a18df504f4677b65129d9ab14c7c597e3eb/src/btdmp.md#L78-L80) describe bit 4 as empty; [libteak](https://github.com/blocksds/libteak/blob/1e00eda55e90af3021e8b357ed2fbf37eac5097b/include/teak/btdmp.h#L54-L62) says not empty. Record raw 82C2h after 0, 1, 8 and 16 writes with TX stopped, then after flush. Test 82C0h independently with controlled RX input. Without that input, only reset and flush are observable. Time watermark and underrun events at each divider. |
| `sound.sndex.ratio`, `sound.sndex.i2s`, `sound.sndex.mute` | Feed distinct left and right markers from NITRO and DSP. Compare gain, channel order, cadence and underrun at both rates with mute toggled. |
| `sound.revised`, `sound.mic.source` | Compare sound DMA and playback with SCFG_EXT7 bits 1 and 2 varied independently. Compare a calibrated input at the microphone FIFO against the same stimulus on each host capture path. |

#### Backup chip coverage (small to medium)

- Missing: EEPROM, FRAM and three serial flash sizes are modeled. `nds_bk_set` has no NAND-style device, and the serial command model does not handle cartridge infrared passthrough. Chip identification uses a fixed flash ID family with size codes.
- Why: a program can pick the wrong save protocol, fail to save or see the wrong chip ID.
- Where: `runtime/guests/nds/backup.c`, `runtime/guests/nds/cart.c`, `runtime/guests/nds/settings.c`.
- Read first: GBATEK's cartridge backup tables and the runtime size and command tests.
- Verify: check IDs, address widths, page writes and save reloads for one additional chip at a time.
- **Good first issue:** a chip-table audit with tests.

#### Cartridge slot accessories (small to medium)

- Missing: Slot-2 addresses are decoded but return open-bus results instead of reaching an accessory. No rumble or RAM expansion is attached.
- Why: A program reading an expansion accessory sees open bus instead of a device reply.
- Where: `runtime/guests/nds/mem.c` and the bus paths for both CPUs.
- Read first: GBATEK's Slot-2 section, including bus ownership.
- Verify: a synthetic ROM detects the chosen accessory, checks reads and writes from the owning CPU, and still sees the empty-slot result with it disabled.

#### Encryption and keys (out of scope, 44 rows)

- Missing on purpose: Relift doesn't include console encryption, keys or a way to decrypt protected content, and patches that add them aren't accepted. These rows stay partial or missing:
  - DSi AES unit (`aes.cnt.fifo`, `aes.cnt.mac`, `aes.cnt.key`, `aes.cnt.mode`, `aes.cnt.irq`, `aes.blkcnt`, `aes.wrfifo`, `aes.rdfifo`, `aes.iv`, `aes.mac`, `aes.key.normal`, `aes.key.x`, `aes.key.y`, `aes.key.schedule`, `aes.mode.ctr`, `aes.mode.ccm`, `aes.ndma`, `aes.modcrypt`, `aes.emmc`, `ndma.start.arm7.aesin`, `ndma.start.arm7.aesout`): the encryption chip, its key slots, and the DMA that feeds it.
  - DSi AES registers (`arm7:0x04004400`, `arm7:0x04004404`, `arm7:0x04004408`, `arm7:0x0400440C`, `arm7:0x04004420`, `arm7:0x04004430`, `arm7:0x04004440`, `arm7:0x04004470`, `arm7:0x040044A0`, `arm7:0x040044D0`): the control, data and key registers of the same chip.
  - Cartridge encryption registers (`arm9:0x040001B0`, `arm9:0x040001B4`, `arm9:0x040001B8`, `arm9:0x040001BA`, `arm7:0x040001B0`, `arm7:0x040001B4`, `arm7:0x040001B8`, `arm7:0x040001BA`): the KEY1 and KEY2 seed registers of the card slot, on both CPUs.
  - Protected cartridge areas (`cartridge.modcrypt.decrypt`, `cartridge.cmd.3d`, `hdr.securedisable`, `secure.area`, `secure.id`): encrypted DSi program areas, the command that unlocks them, and the secure area with its header fields.
- Why: Relift only takes programs and data that are already decrypted, so importing one doesn't need any of this. The rows still count as missing, so the Nintendo DS bar can't reach 100%.
- What this affects: A program that uses the AES chip for its own data while it runs won't work correctly. AES is a public standard, so support without any console keys can be discussed once a real program needs it.
- Where: `docs/coverage/nds/`. Don't attach keys, protected data or console dumps to an issue.

**Additional DS/DSi console evidence**

These are outstanding observations, not authorization for console writes. Read-only baselines do not settle events or transitions. Do not use installed data, protected flash, power/reset operations, or wireless settings to obtain them.

| IDs | Missing observation |
| --- | --- |
| `dsiware.save.banner` | Compare a stock launcher’s two authored test-banner selections (valid versus missing or invalid `banner.sav`) and which icon it actually renders; Relift preview and backing-file persistence alone do not establish stock routing. No installed-title changes for the planned follow-up. |
| `gpio.datain` `gpio.headphone` | Compare idle and jack-in/jack-out GPIO data and IF2 samples, with an unaffected bit and the actual stock output route as controls; do not write pin directions. |
| `gpio.edge` `gpio.enable` | Compare IF2 and raw input for each directed edge and independently masked/unmasked source using only a separately audited owned input and restoration procedure. A raw line transition alone does not prove configurable IRQ selection. |
| `gpio.powerbutton` | To establish the full row, compare GPIO6 polarity, pulse length and IF2 for released and ordinary short tap on a safely prepared console. Excluded from the proposed one-run probe because it involves the power button. |
| `i2c.bptwl.backlight` `i2c.bptwl.volume` | Compare the raw level byte and visible or acoustic level after ordinary stock adjustment, then check cold persistence separately. No MCU level writes. |
| `i2c.bptwl.buttons` | With ordinary stock volume use, distinguish increase and decrease, compare the resulting volume levels and status/IRQ latch before and after the event. Do not simulate buttons by writing MCU registers. |
| `i2c.bptwl.calibration` | Compare passive `60h–62h` state around an independently witnessed stock calibration. Idle readback does not show completion or ownership of the controls; do not issue a recalibration command. |
| `i2c.bptwl.irq` `i2c.bptwl.power` `i2c.bptwl.tapdelay` | Need distinct stock short and held events with timed raw GPIO6/IF2 and first/second `10h` status reads, plus an independent threshold/enable observation. No do-it-yourself power setup and no power button in the proposed follow-up. |
| `i2c.bptwl.shutdown` | Requires an independently captured stock shutdown sequence with the final event/IRQ and display transition observed before power loss. The planned follow-up must not cause shutdown. |
| `i2c.bptwl.sleep` | Compare `21h` and stock lid/cartridge state before sleep and after ordinary wake, without issuing an MCU write; a single idle byte does not prove either effect. |
| `i2c.bptwl.xl` | Need a DSi XL and ordinary DSi control: read `50h–51h` and observe stock XL-specific activity independently. Do not write `51h` or scan undocumented I2C addresses. |
| `ndma.revised.dma` | Need timing and original-DMA completion/IRQ on the same owned scratch transfer in both SCFG_EXT bit-0 states, with unaffected channels as controls. Requires independent ownership and auditable restoration before any write. |
| `ndma.start.arm7.wifi` | Show that a real NTR wireless request, rather than adjacent mode or immediate request, starts the owned NDMA channel, and measure the first beat and completion. Do not change stock radio settings or use live wireless in the one-run probe. |
| `ndma.start.arm9.dispsync` `ndma.start.arm9.mainmem` | Compare each trigger independently on a bounded scratch-render interval: no-trigger control, first eligible edge, exact transfer footprint, and completion/IRQ. Distinguish display sync from main-memory-display requests. |
| `nwram.overlap.slot` | Compare two separately seeded, verified-owned banks mapped to the same slot, recording visible read winner and independent post-unmap write destinations. Current evidence does not establish exclusive bank ownership or restoration. |
| `tsc.adc.mic` `tsc.dac` `tsc.headphone` | Measure stock routing with jack present/absent and a bounded synthetic signal; distinguish ADC and DAC activity, headphone/speaker routing and mute, and sample cadence/gain/flags. Store aggregates only, not recordings, and do not write codec routing. |
| `tsc.beep` | Compare observed stock generator start, cadence, duration and end/status with bypass or idle controls. No triggering or volume changes in the proposed passive run. |
| `tsc.flash.spi` | No vendor flash dump. Need documented SPI identity/status and independent synthetic fixtures for the 128 KiB/4 KiB boundaries, mirrors, and access rules; never read AP settings or write/erase the console flash. |
| `tsc.init` `tsc.mode.dsi` | Compare two separately authored header modes, first SPI/page state, bounded CS-held and released transactions, and actual startup protocol and page/index transitions. A later read of one default is not the initialization or switch sequence. |
| `tsc.page0.pll` `tsc.page0.codec` | Compare stock clock/prescaler, word-length and routing registers against measured sample cadence and power/status transition. Passive readback does not establish PLL lock, alternate format timing or clock mux effects. |
| `tsc.page0.status` `tsc.page0.pins` | Compare raw pins and sticky flags before and after ordinary headphone/jack state change; observe first and second reads for clear-on-read separately. Do not change pin supplies or drive directions. |
| `tsc.page0.agc` `tsc.page0.dacadc` `tsc.page1` | Compare line-out and existing ADC response for silence/reference waveform with control readback, status and ramp over time. Need an independent source for effects of alternate gain, mute, bias and routing; no live codec data writes in a passive run. |
| `tsc.page4.adccoef` `tsc.page8.daccoef` `tsc.page20.instr` | Read only documented endpoints and compare alias, width and reset state. Full rows also require independently established write visibility, sample effects, or instruction-RAM behavior. Do not place or execute replacement codec instructions. |
| `tsc.pm.spi` | Need device-0 indexed readback across both boot modes and exact chip-select isolation from interleaved touch traffic, plus documented effects not shown by readback. Do not issue PM writes or include this in the one-run plan. |
| `tsc.touch.aux` `tsc.touch.pressure` `tsc.touch.temp` | Compare independent raw conversion words, mode bits, first and stable sample under the relevant physical input. A disabled or unchanged word under stock configuration does not prove the conversion. Never force external electrical stimulus. |
| `tsc.touch.xy` | Compare two fixed positions plus moving pen and release at controlled points in a held burst, with direct and buffered reads and exact MSB/LSB pair alignment. Stable-coordinate reads do not establish update and pen-edge behavior. |

### Master System, Game Gear and SG-1000 (`sms`)

#### Extend static code discovery (large)

- Current: an ordinary build uses static discovery; an oracle trace is optional. Tests already cover a RAM-derived bank number and code copied into RAM.
- Missing: broader proof that discovery finds all reached code without relying on a trace, including computed jumps and reused return addresses.
- Why: a missed target stops the built program. A false code range can overlap instructions that actually execute.
- Where: `relift/src/sms.rs`, `guests/sms/analyze` and `guests/sms/guest/src/code.rs`.
- Read first: the existing discovery tests and the console's bank and memory rules.
- Verify: build without a trace; compare with a separate oracle run. Check that the discovered set includes the executed locations without overlapping them incorrectly.

Build-time proof depends on how each site obtains its bytes or address:

| Z80 form | Provable from authored cartridges | Leave unresolved when |
| --- | --- | --- |
| `JP (HL/IX/IY)`, including jump tables | A bounded immutable table or reachable stores establish a finite set of complete targets. | The index or target depends on opaque input without a proved finite domain. |
| RAM `JP`, `JR`, `DJNZ` or `CALL` | The reached writes establish exact or correlated finite operand bytes, with fallthrough checked separately. | An executed operand comes from an opaque source; do not substitute zero or guess a target. |
| `RET`, `RETI`, `RETN`, including reused returns | A matched frame or proved stack writes determine the popped word. | The effective stack pointer or return word is genuinely unknown. |
| Bank or slot selection | Bounded writes determine the selector under a supported mapper. | The board mapping or relevant selector input is unknown. |
| RAM fetch, including unwritten RAM and cart SRAM | Reachable writes or copies establish the instruction bytes at the exact fetched address. | Bytes depend on power-on RAM, external save contents, or an unknown mapping. |

#### Discovering RAM opcode variants without a trace (medium)

- Current: static discovery follows code copied to RAM. Builds can also use traces to emit alternate opcode forms at a RAM address; the runtime selects by current bytes and reads operands live.
- Missing: add a no-trace discovery test for a routine that changes opcode forms at run time. Add analysis for any build-time-determinable patch site the test shows is missed.
- Why: copied code is not proof that discovery follows later writes that change an opcode. An unknown form still stops.
- Where: `guests/sms/analyze`, `guests/sms/guest/src/program.rs` (`lift`, `same_opcodes`) and `runtime/guests/sms/run/run.c` (`ram_matches`).
- Read first: the copied RAM fixture and the GBA RAM variants (`rl_gba_cpu_variant`).
- Verify: a synthetic ROM changes an opcode twice and matches the oracle without feeding its trace to the build. An unknown variant must stop, never interpret.

#### More mappers, SC-3000 and peripherals (medium)

- Missing: Sega, Codemasters and Korean cartridge mappings are supported (and there is a BIOS mapping). The importer takes `.sms`, `.gg` and `.sg`; the input model supplies a pad, not an SC-3000 keyboard, light phaser, paddle or sports pad.
- Why: software that uses a different cartridge or controller cannot use it.
- Where: `guests/sms/formats`, `relift/src/sms.rs`, `runtime/guests/sms/sms.c`, `core/input/src/native.rs`.
- Read first: SMS Power's mapper and controller pages.
- Verify: synthetic ROMs for the chosen mapper or port and a public device test where one exists.

#### Master System VDP revision selector

- In standalone Master System games, Graphics > Video chip selects `315-5246` (Later Master System, default) or `315-5124` (Original Master System). It is saved for that cartridge and read on the next start. An absent or unrecognized saved value uses the later chip. Other console families do not show the choice.
- The lifted fixtures verify the original first blue level, its restricted horizontal zoom, and its ordinary 192-line layout for selector 1110. This does not settle other revision-specific hardware rows below.

#### Master System family rows that need hardware or source reconciliation

This table records the gaps that cannot be closed from a complete public software contract. Board/part rows need an identified device and the listed behavior. Conflicting-source rows specify the experiment that would distinguish the descriptions. Nominal software paths and tests do not replace those observations.

| Table | Row | Blocker | Measurement or missing fact | References |
|---|---|---|---|---|
| `modes` | `vdp.gg.crop` | Console | On a named Game Gear ASIC in native GG mode, position two opaque sprites so their only shared dot lies at VDP x=47, 48, 207, or 208 and y=23, 24, 167, or 168. Read `$BF` once after the tested line and before any later overlap; capture D5 collision, D6 overflow, and the LCD edge pixels. Repeat with either sprite transparent and with eight versus nine eligible sprites. With a distinct tile tag on each side of the crop, toggle R0 D5, D6, and D7 individually and step R8/R9 through 0, 1, 7, and 8; capture the fixed and scrolled regions at both LCD edges. Run native and SMS compatibility modes separately. Existing software tests establish the 160×144 viewport and off-LCD sprite admission, not these interactions. | <https://www.smspower.org/Development/Sprites> (§ Table parsing); <https://www.smspower.org/Development/VDPRegisters> (§ Register $00) |
| `modes` | `vdp.r1.b2` | Console | For a named TMS9918A-family VDP, toggle physical R1 D2 alone with an asymmetric opaque background and sprite and otherwise identical register traffic; reissue each VRAM address after the register write. Compare pixel output, status and interrupt transitions across the toggle. TI calls the bit reserved, not guaranteed inert; only the TMS branch lacks this observation. | <https://archive.org/download/Texas_Instruments_TMS9918A/Texas_Instruments_TMS9918A_djvu.txt> (§2.2.2, TI bit 5); <https://www.smspower.org/Development/VDPRegisters#reg1> (R1 D2) |
| `modes` | `vdp.r1.b4` | Console | On confirmed 315-5124, compare raw mode B (R0=$06, R1=$50) against ordinary Mode 4 and ordinary Text. Seed distinct name/pattern/CRAM sentinels; capture per-cell pixels and sprite/status output with scroll locks off and on. The public selector matrix identifies invalid Text, but does not establish the exact original-chip fetch, palette or pixel behavior. | <https://www.smspower.org/Development/Modes> (mode B); <https://www.smspower.org/uploads/Development/msvdp-20021112.txt> (§§6–7) |
| `modes` | `vdp.r1.b7` | Board or part | Use the `tms:vramsize` cross-mode port/renderer probe on identified stock TMS9918A/9928A boards with the DRAM part and wiring recorded. Establish whether the TMS9929A/16-KiB permutation carries over; do not assume it for documented 4-KiB DRAM or other chips. The SMS/GG no-effect branch does not need another measurement. | <https://archive.org/download/Texas_Instruments_TMS9918A/Texas_Instruments_TMS9918A_djvu.txt> (§§2.2.2, 3.1.2–3.1.3); <https://www.smspower.org/uploads/Development/tms9918a.txt> (§2.1, TMS9929A capture) |
| `modes` | `vdp.r0.b0` | Conflicting sources | Mark III manual calls D0 external sync and mandates 0 without specifying asserted behavior; MacDonald assigns no-sync/monochrome to D0 but attributes sync loss/fade to D1 nearby; wiki says D0 no effect on GG and external sync on TMS. Runtime only stores the bit. Isolate D0/D1 on a known SMS part and observe the video/sync waveform; separately preserve GG no-op and TMS external video distinction. | <https://www.smspower.org/Development/VDPRegisters#reg0> (R0 D0); <https://www.smspower.org/uploads/Development/msvdp-20021112.txt> (§7 R0 D0 and adjacent fade note); <https://www.smspower.org/Development/SMSOfficialDocs> (VDP Register 0 ES); <https://archive.org/download/Texas_Instruments_TMS9918A/Texas_Instruments_TMS9918A_djvu.txt> (§3.5) |
| `modes` | `mapper.315-5208` | Board or part | Generic Sega mapper already handles 16 KiB windows and fixed $0000–$03FF (sms.c cart_read/cart_write); no chip-qualified consumer. Identify a confirmed 5208 PCB and verify all eight banks, over-range bank/address-line behavior and reset state against a board trace; the source gives capacity and pinout, not a full state machine. | <https://www.smspower.org/Development/SMSPagingChips> §The 315-5208 Paging Chip |
| `modes` | `mapper.315-5235` | Board or part | Generic mapper/RAM banking exists; no 5235 selector or CE1/CE2 consumer. Confirm 32-bank selection, SRAM enable/window and dual-ROM enables on a documented PCB; source labels capacity/SRAM as beliefs. | <https://www.smspower.org/Development/SMSPagingChips> §The 315-5235 Paging Chip |
| `modes` | `mapper.315-5365` | Board or part | Generic Sega mapper already provides the three windows; no 5365-qualified consumer. Confirm 32 banks and frame-0 fixed prefix against a known PCB, plus register masking and whether header/board wiring exposes SRAM (source says unknown). | <https://www.smspower.org/Development/SMSPagingChips> §The 315-5365 Paging Chip |
| `modes` | `vdp.m0011` | Console | SMS/GG table names Text+Graphics II; MSX TMS evidence predicts text over three pattern banks with R4 masking. Need actual SMS1/SMS2/GG tile-fetch and sprite-disable outputs across row-bank boundaries and R4 states; main falls through to backdrop. | <https://www.smspower.org/uploads/Development/msvdp-20021112.txt> (§6, 0011); <https://www.smspower.org/uploads/Development/tms9918a.txt> (§3.5, MSX TMS9918A) |
| `modes` | `vdp.m0101` | Console | Text+Multicolor is named, but fixed 4:2 text/backdrop stripes, 8-dot margins, inactive sprites and ignored VRAM are only described on MSX TMS. Need matching SMS-family output and status probes; main falls through to backdrop. | <https://www.smspower.org/uploads/Development/msvdp-20021112.txt> (§6, 0101); <https://www.smspower.org/uploads/Development/tms9918a.txt> (§3.7, MSX TMS9918A) |
| `modes` | `vdp.m0110` | Console | Graphics II+Multicolor is named; MSX predicts multicolor blocks with three masked banks. Need SMS-family per-bank addresses and legacy sprite behavior, not just a mode-value check; main falls through to backdrop. | <https://www.smspower.org/uploads/Development/msvdp-20021112.txt> (§6, 0110); <https://www.smspower.org/uploads/Development/tms9918a.txt> (§3.6, MSX TMS9918A) |
| `modes` | `vdp.m0111` | Console | All legacy selects asserted; MSX reports the same table-independent stripe output as 0101. Verify that equivalence, margins, palette and sprite/status behavior on actual SMS-family VDPs; main falls through to backdrop. | <https://www.smspower.org/uploads/Development/msvdp-20021112.txt> (§6, 0111); <https://www.smspower.org/uploads/Development/tms9918a.txt> (§3.7, MSX TMS9918A) |
| `modes` | `vdp.invalid` | Console | Text-shaped CRAM output, fourfold tile repetition and cell-local scroll/glitch cases are described, but exact fetch/palette/lock outputs by part need captures. For exact 1001 main background/sprite dispatch falls to backdrop/no sprite, despite notes' broad description as 192-line Mode 4; assert real output and $BF status. | <https://www.smspower.org/Development/Modes> (1001); <https://www.smspower.org/uploads/Development/msvdp-20021112.txt> (§6 Invalid text) |
| `modes` | `vdp.m1101` | Console | Both revisions say invalid text, not ordinary Mode 4 or blank. Compare 1101 with 1001 over asymmetric VRAM, CRAM, R8/R9 and display/lock states on actual parts; exact aliasing and glitches are unverified. Main has no renderer for 0xD. | <https://www.smspower.org/Development/Modes> (1101); <https://www.smspower.org/uploads/Development/msvdp-20021112.txt> (§6 Invalid text) |
| `modes` | `vdp.m1111` | Console | Later SMS2/GG branch is documented normal 192-line Mode 4 and can be tested in software; original branch is invalid text and needs the console-exact oracle. Main routes 0xF to Mode 4 for every revision. | <https://www.smspower.org/Development/Modes> (1111); <https://www.smspower.org/uploads/Development/msvdp-20021112.txt> (§6) |
| `modes` | `vdp.rev` | Console | Public portions: part numbers not shell names; original legacy address masks, height restriction and zoom differences versus later chip. Main notes only height/GG color; tile_row also has R2 masking, not R3–R6 masks or all revision paths. Cover documented subcases in software; whole revision row still needs exact verified original/later captures for reported unresolved address/bitplane side effects. | <https://www.smspower.org/Development/SMS1SMS2VDPs> (315-5124/315-5246); <https://www.smspower.org/Development/VDPRegisters> (R2–R6 and Miscellany); <https://www.smspower.org/uploads/Development/msvdp-20021112.txt> (§§1,6–7,10,15) |
| `modes` | `vdp.tectoy` | Board or part | Known part and some board families/test photos only. Need identified 315-5681-equipped TecToy board, reproducible register/pixel/status traces against 315-5124/315-5246 control and a distinct runtime consumer/profile. Do not generalize from shell or photo alone. | <https://www.smspower.org/Development/TecToyVDP> (315-5681 and five photographed tests); <https://www.smspower.org/Development/SMS1SMS2VDPs> (TecToy note) |
| `modes` | `vdp.scroll.h` | Console | Per-line latch, 32-column wrap, zero top 16 lines with R0 D6 and left blank mask are software-testable; unmasked fine-scroll pixels x0..6 can display sprite-0 data and MacDonald explicitly leaves selection unknown. Main returns empty bg there; console scanline/pixel vectors needed for whole raw-edge behavior. | <https://www.smspower.org/Development/Tilemap> (Horizontal Scrolling); <https://www.smspower.org/uploads/Development/msvdp-20021112.txt> (§9 Horizontal scrolling) |
| `modes` | `cpu.im0` | Console | Shared lift Entry::Im0 assumes acknowledge byte $FF/RST $38; arbitrary injected opcode is not implemented. Generic Z80 semantics are public, but Sega official software only promises IM1; capture SMS/GG acknowledge bus (including board/open-bus conditions) and prove actual guest-visible opcode, stack/PC and cycles instead of treating $FF as measured. | <https://www.smspower.org/Development/InterruptMechanism> §Interrupt Mode 0; <https://www.smspower.org/Development/SMSOfficialDocs> §The CPU → INT |
| `modes` | `cpu.im2` | Console | cpus/z80/tests/lift.rs interrupt_entries checks the fixed-$FF pointer crossing $40FF/$4100 and 19 T-states; no SMS/GG source of the acknowledge byte is modeled. Capture native acknowledge behavior, then test selected low byte including odd input and little-endian two-read/stack/PC effects under the actual machine path. | <https://www.smspower.org/Development/InterruptMechanism> §Interrupt Mode 2; <https://www.smspower.org/Development/SMSOfficialDocs> §The CPU → INT |
| `modes` | `mem.card` | Board or part | $3E stores card-enable but sms_peek has no card image/source. Add a card-slot consumer and check card/cart selection and simultaneous-media priority (SMS card first, Mark III cart first) separately from Card Catcher/3D adaptor wiring; cartridge SRAM named cardram is not this slot. | <https://www.smspower.org/Development/CardSlot> §§Introduction, Selection, 3D Glasses Adaptor; <https://www.smspower.org/Development/Port3E> §Port bits |
| `modes` | `mem.bus` | Board or part | Address/port decode and a default $FF pull-up are modeled; no connector-level consumers for chip selects, #CONT/KILLGA or the Japanese #CSRAM input. Need a named cartridge/card/expansion consumer with traces matching asserted/deasserted selects, I/O inhibition and RAM override on the appropriate connector. | <https://www.smspower.org/Development/BusSignals> §§Memory related signals, IO related signals, Special note for SG-1000/SC-3000/Mark III/Japanese Master System |
| `modes` | `sys.bios` | Console | notes.tsv says partial: SMS_MAPPER_BIOS banks a single image and synthetic machine_test proves unmap; stage reads a separate BIOS only for CV/MSX1 and ordinary SMS/GG starts post-BIOS. Verify revision-specific cold boot, SMS slot choice and live GG $0000–$03FF overlay-to-cart handoff with reference console observation and an authorized input if later needed; synthetic mapping alone does not establish revision parity. | <https://www.smspower.org/Development/BIOS> §boot mapping; <https://www.smspower.org/Development/Port3E> §GG BIOS mapping; <https://smspower.org/Development/BIOSes> §Feature Overview |
| `modes` | `sys.sc3000` | Board or part | .sc local classification falls back to Sg1000 and MSX's 8255 is not wired to SC-3000. Add a distinct machine/keyboard-cassette/cartridge consumer and validate PPI decode, matrix, cassette and port mirrors against the named SC-3000 IN/OUT profile; SMS Power explicitly lacks most SC-3000 port info. | <https://www.smspower.org/Development/IOPortMapSG> §SC-3000 columns; <https://raw.githubusercontent.com/mamedev/mame/master/src/mame/sega/sg1000.cpp> §sc3000_state, sc3000_base |
| `modes` | `snd.fm.detect` | Board or part | The integrated Japanese hardware, export SMS and Game Gear paths have software witnesses. On the same Mark III with and without the external FM unit, use an authored `$F2` detector with the normal I/O-disable sequence, alternate `$00` and `$01`, and capture D0–D2 after each write, including cold-start values. With the unit absent, repeat with two known port `$00` values to distinguish the documented fallback from an idle pull-up. An integrated YM2413 result does not verify the external unit. | <https://www.smspower.org/Development/FMChipDetection>; <https://www.smspower.org/Development/AudioControlPort> (§ Mute control) |
| `modes` | `snd.mute` | Board or part | Japanese SMS's four write modes are tabled in sms.c, audio.c gates both sources and audio_test checks FM audible. Mark III FM unit is not separately represented: add a named unit consumer and assert actual mix/readback for all four writes (mutually exclusive versus both/both-off on Japanese SMS), including the clocked transition, not just stored bits. | <https://www.smspower.org/Development/AudioControlPort> §Mute control; <https://www.smspower.org/forums/17760-FMPSGMixTestingTheAudioControlPort> §board observations |
| `modes` | `snd.psg.tone` | Conflicting sources | Ordinary square-wave frequency/pitch is tested; psg_test explicitly requires period 1 to toggle each PSG tick, like ares, whereas SMS Power describes 0/1 constant +1 for sample playback. Reconcile with a same-revision Sega digital/analog observation of periods 0, 1, 2 and phase on a mid-wave pitch write, then prove the chosen boundary; do not treat the emulator's current result as silicon evidence. | <https://smspower.org/Development/SN76489> §Tone channels and Playing samples on the PSG; <https://raw.githubusercontent.com/ares-emulator/ares/master/ares/component/audio/sn76489/sn76489.cpp> §SN76489::Tone::clock |
| `modes` | `snd.psg.imperfect` | Console | Runtime has ideal unipolar PSG plus host averaging, not calibrated AC decay/clipping. Need board-labelled SMS1/SMS2/GG capture of held levels, step changes and pulse/noise response with output/load specified; source supplies qualitative decay and SMS2 clipping, no quantitative constants or tolerance. | <https://smspower.org/Development/SN76489> §The imperfect SN76489 and Emulating imperfection |
| `registers` | `tms:vramsize` | Conflicting sources | The wiki labels the modes 4/16 KiB; MacDonald reports all 16 KiB remain accessible on a populated SC-3000H in 4K mode, with different address multiplexing. tms9918.c:29,236–251,270 stores R1.7 but never remaps addresses. Resolve the Sega board profile and verify physical mapping with distinct bytes at addresses differing in A6–A13, switching the bit between writes, reads and table fetches; do not implement a 4 KiB mask from the label. | <https://www.smspower.org/Development/VDPRegisters?action=print> (§ Register $01, TMS9918A bit 7); <https://www.smspower.org/uploads/Development/sc3000h-20040729.txt> (§6, column/row address table) |
| `registers` | `0x03` | Board or part | sms_in/out stores and reads the GG TX byte; no serializer or peer. Capture TX start/data/stop sequence, busy and back-to-back writes through a real GG EXT link/known peer, and verify GG SMS-mode and SMS I/O-control alias behavior independently (SMS1 open bus vs SMS2/GG $FF). | <https://www.smspower.org/Development/IOPortMapGG> (row $03, both modes); <https://www.smspower.org/uploads/Development/smstech-20021112.txt> (§3, GG/SMS maps and reset bytes) |
| `registers` | `0x04` | Board or part | sms_in reads gg_receive initialized to $FF; sms_out has no native GG RX case. Need a real EXT peer to drive distinct bytes, capture RX visibility/overrun and determine write/clear effects; separately prove SMS/SMS-mode memory-control alias and revision-specific undriven read. | <https://www.smspower.org/Development/IOPortMapGG> (row $04, both modes); <https://www.smspower.org/uploads/Development/smstech-20021112.txt> (§3, GG/SMS maps and reset bytes) |
| `registers` | `0x05` | Board or part | sms_in/out only preserve D7–D3; low status, transfer timing and interrupts are absent. With known EXT peer, characterize status edges, baud selections, read/write clear behavior and IRQ/NMI gating; separately verify SMS/SMS-mode I/O-control alias and revision-specific read. | <https://www.smspower.org/Development/IOPortMapGG> (row $05, both modes); <https://www.smspower.org/uploads/Development/smstech-20021112.txt> (§3, GG/SMS maps and reset bytes) |
| `registers` | `sg:0x41` | Console | sg_out already routes the write to PSG; sg_in returns constant $FF, not an observed open bus. Prove PSG write in software and record IN $41 on identified stock SG revisions with varied previous/refresh bytes to determine actual undriven behavior; SC-3000H measurements are not SG proof. | <https://www.smspower.org/Development/IOPortMapSG> (row $41); <https://www.smspower.org/uploads/Development/sc3000h-20040729.txt> (§4, floating bus) |
| `registers` | `sg:0x7E` | Console | machine_test.c:314 asserts model $FF on IN $7E and sg_out routes writes to PSG. Need nontrivial PSG OUT at $7E and real SG IN with changed refresh/bus stimulus; the current assertion cannot distinguish floating bus from pull-up and only proves no modeled V counter. | <https://www.smspower.org/Development/IOPortMapSG> (row $7E); <https://www.smspower.org/uploads/Development/sc3000h-20040729.txt> (§4, floating bus) |
| `registers` | `sg:0x7F` | Console | sg_out dispatches PSG; sg_in returns $FF. Verify PSG OUT and capture undriven IN with different preceding/refresh values on stock SG, distinguishing floating bus, pull-up, and SMS-style H counter. | <https://www.smspower.org/Development/IOPortMapSG> (row $7F); <https://www.smspower.org/uploads/Development/sc3000h-20040729.txt> (§4, floating bus) |
| `registers` | `sg:0xC1` | Conflicting sources | Wiki says P2 at $C1; MAME stock SG decodes controllers only at $DC–$DF. sg_in returns fixed $FF for odd addresses. Compare $C1/$DD with P2 left/right/TL/TR changing on a named SG revision with no expansion, and prove OUT is inert for the applicable profile. | <https://www.smspower.org/Development/IOPortMapSG> (row $C1); <https://raw.githubusercontent.com/mamedev/mame/master/src/mame/sega/sg1000.cpp> (sg1000_io_map/peripheral_r) |
| `registers` | `sg:0xF0` | Conflicting sources | Wiki says Joypad 1, MAME stock SG does not decode $F0, and runtime aliases all even ports in this range to P1. Read $F0 vs $DC with alternating P1/P2 bits and distinct undriven bus stimuli on real SG; confirm no supported write consumer. | <https://www.smspower.org/Development/IOPortMapSG> (row $F0); <https://raw.githubusercontent.com/mamedev/mame/master/src/mame/sega/sg1000.cpp> (sg1000_io_map) |
| `registers` | `sg:0xF1` | Conflicting sources | Wiki says Joypad 2; MAME stock SG does not decode $F1. Runtime $FF could hide missing P2 or missing open-bus behavior. Read $F1 vs $DD with P2 bits toggled on real SG and verify the write side is inert. | <https://www.smspower.org/Development/IOPortMapSG> (row $F1); <https://raw.githubusercontent.com/mamedev/mame/master/src/mame/sega/sg1000.cpp> (sg1000_io_map) |
| `registers` | `sg:0xF2` | Conflicting sources | Wiki says Joypad 1; MAME stock SG does not decode $F2. Runtime aliases $F2 to P1. Compare $F2/$DC with changing P1, no FM or expansion, and varying prior bus state on named hardware; verify OUT cannot select an FM or other peripheral. | <https://www.smspower.org/Development/IOPortMapSG> (row $F2); <https://raw.githubusercontent.com/mamedev/mame/master/src/mame/sega/sg1000.cpp> (sg1000_io_map) |
| `registers` | `pad:paddle` | Conflicting sources | Standalone SMS has no paddle; Genesis mdio.c:sms_paddle_lines and mdsms_paddle_test.c cover clocked nibbles on another host path. Japanese HPD-200 TR/free-running high/low nibble and TL are public; export code assumes TH-select and user reports claim Japanese paddle works on export. Resolve modes with real accessory/console captures of TL, TR and nibbles, phase/period and response to TH; do not treat the export inference as a spec. | <https://www.smspower.org/Development/Paddle> (§ How it works, Detection, The non-Japanese paddle/The confusion) |
| `registers` | `pad:phaser` | Board or part | sms_out models an output TH transition and machine_test.c:226 asserts it, not optical TH input. Need a Phaser and raster/reference display capture for TL trigger, bright/dark TH pulse phase/polarity, latch edge/coordinates, and both controller positions; connect host aim/light sensing and prove guest $DD/$7E/$7F behavior. Wiki describes active-low optical latch; existing output-rise test cannot decide it. | <https://www.smspower.org/Development/LightPhaser> (§ Connections; Technical details); <https://www.smspower.org/uploads/Development/smstech-20021112.txt> (§4, Port $3F) |
| `registers` | `pad:rapid` | Board or part | No SMS device/consumer. Identify the inline unit revision and capture TL/TR against held/released buttons independently with each switch off/on; use measured pulse cadence/duty/phase and passthrough to drive guest-visible pad reads. A generic turbo toggle is not evidence for this unit. | <https://www.smspower.org/Development/RapidFireUnit> (§ Overview; Schematic) |
| `registers` | `mem:0xFFF8` | Board or part | With the Japanese built-in output and a separate card-slot adapter, alternate writes `$00`, `$01`, `$FE`, `$FF` at `$FFF8` and record which shutter is open plus the transition relative to the write. Repeat without an adapter on an export SMS; verify the RAM byte remains readable independent of shutter hardware. A guest reading its own RAM write does not prove the shutter latch. | <https://www.smspower.org/Development/3DGlasses> (§ Software and Physical interfaces) |
| `registers` | `mem:0xFFF9` | Board or part | Repeat the `$FFF8` shutter capture for each of `$FFF9`, `$FFFA`, and `$FFFB`, resetting to the opposite shutter between writes. Use `$FFF7`, `$FFFC`, and the RAM mirror `$DFF8` as address-decode controls, capturing both shutter behavior and RAM reads separately. | <https://www.smspower.org/Development/3DGlasses> (§ Software interface) |
| `registers` | `pad:3d` | Board or part | sms_write stores normal mirrored RAM but neither drives a latch nor presents shutter state. Need the adapter or Japanese built-in output and a glasses/shutter consumer: demonstrate complementary open states at bit 0 high/low, sync to frame, optional adapter and no response on unsupported hardware. Digital register decode is separately software-testable. | <https://www.smspower.org/Development/3DGlasses> (§ Software interface; Physical interface) |
| `registers` | `sg:ppi` | Conflicting sources | Pin description says active-low while matrix prose says 1 for pressed. No SC-3000 path in sms.c; generic ppi8255.c is used by MSX, not proof. Set $DF=$92, drive each $DE row, verify raw A/B polarity for released/key-held and ghosting, row 7 pad, port C readback, and neutral/exercised cassette, printer and /CONT pins on a named SC-3000 model. | <https://www.smspower.org/Development/Keyboard> (§ Overview, Ports A/B/C and key matrix); <https://www.smspower.org/uploads/Development/sc3000h-20040729.txt> (§§4–5) |
| `registers` | `0x3F:bits` | Console | sms_out models all SMS direction bits, export levels and Japanese TH behavior; machine_test.c:32,226 exercises some settings. It skips GG entirely, whereas the port maps document writes and MAME marks GG SMS-mode effects unconfirmed. Verify D0–D7 via pin/readback per region, direction, console/mode and reset default, including actual GG native/SMS-mode behavior and Mark III absent TH. | <https://www.smspower.org/Development/PeripheralPorts> (§ Port $3F and mirrors); <https://www.smspower.org/Development/RegionDetection> (§ Master System); <https://raw.githubusercontent.com/mamedev/mame/master/src/mame/sega/sms_m.cpp> (gg_io_control_w) |
| `registers` | `0xDD:bits` | Board or part | sms_in has pad/TH and reset logic, but D5 is always high in this path, and the old notes only give idle levels. Prove D0–D3 P2, D6/D7 TH and D4 reset/no-reset profiles, then drive CONT with a real cartridge-slot consumer or fixture to verify D5 is not just idle high; distinguish SMS2/GG absent lines. | <https://www.smspower.org/Development/PeripheralPorts> (§ Port $DD, D5 CONT and D4 Reset); <https://www.smspower.org/Development/CartridgeSlot> (§ Master System, pin 34 CONT); <https://www.smspower.org/uploads/Development/smstech-20021112.txt> (§4, Port $DD) |
| `registers` | `sg:0x0000` | Board or part | sms_peek/write SG path is linear ROM plus RAM; machine_test.c:284 verifies linear $4000 and hole at $8000 for 32 KiB. Full ROM/RAM/etc row needs named SG cartridge hardware that supplies mapped RAM and/or overrides internal RAM, tied to bank/enable behavior and guest read/write across $0000/$BFFF; plain ROM cannot prove consumer wiring. | <https://www.smspower.org/Development/MemoryMap> (§ SG-1000/SC-3000); <https://www.smspower.org/uploads/Development/sc3000h-20040729.txt> (§3, memory-map cartridge examples) |
| `registers` | `sega:shift` | Conflicting sources | Wiki specifies additive wrapping over 32 banks, latched for all slots by a subsequent $FFFD–$FFFF write; inherited ares and sms.c:319,397–411 use OR. On the named 512 KiB mapper distinguish $18 + bank $08 (bank $00) vs OR (bank $18), sweep all shifts, defer effects until a bank write, preserve $0000–$03FF. Other ROM sizes are explicitly undefined by the source. | <https://smspower.org/Development/Mappers> (§ Sega mapper, ROM bank shifting); <https://raw.githubusercontent.com/ares-emulator/ares/0b928930af4cc59ed99e942996f0d3c815379388/ares/ms/cartridge/board/sega.cpp> (read/write romBankUpper) |
| `registers` | `sega:romwrite` | Board or part | sms.c ignores bit 7; machine_test.c:72 proves only that mask ROM remains immutable when set. Need writable-ROM-surrogate/development cartridge consumer: prove bit 7 gates the actual writes in fixed/selected regions, bit clear blocks them and mapped SRAM keeps separate behavior. No retail ROM becoming writable. | <https://smspower.org/Development/Mappers> (§ Sega mapper, ROM Write enable); <https://raw.githubusercontent.com/ares-emulator/ares/0b928930af4cc59ed99e942996f0d3c815379388/ares/ms/cartridge/board/sega.cpp> (write and romWriteEnable) |
| `registers` | `kr:janggun` | Conflicting sources | No Janggun model. Wiki says $0000–$3FFF fixed and D6 of $FFFE/$FFFF sets bit reversal; MAME also banks the first pair via mapper offset 1 and checks D7 for per-8-KiB reversal, with paired writes normalized separately. Use named cartridge board to distinguish writes to $FFFD/$FFFE/$FFFF and $4000/$6000/$8000/$A000, D6 vs D7, nonpalindromic bytes, and mirrored system RAM writes before freezing a fixture. | <https://smspower.org/Development/Mappers> (§ Janggun Mapper); <https://raw.githubusercontent.com/mamedev/mame/master/src/devices/bus/sega8/rom.cpp> (sega8_janggun_device::read_cart/write_cart/write_mapper) |
| `registers` | `0x3E:bits` | Board or part | sms_out stores active-low bits; machine_test.c:176,317 asserts RAM and a BIOS-only image. Card/expansion enables have no consumers, ordinary SMS pad decode ignores io_enable, and GG does not have a concurrent 1 KiB BIOS/cart overlay here. Need named SMS1 card, expansion and cartridge responders plus GG BIOS/cart profile; sweep D7–D2 and priority/disabled sentinels, verify absent lines and D1/D0 per revision rather than promoting flags alone. | <https://www.smspower.org/Development/Port3E> (§ Port bits, Usage, GG BIOS mapping); <https://www.smspower.org/uploads/Development/smstech-20021112.txt> (§4, memory control) |
| `registers` | `0xF2:bits` | Console | The integrated Japanese model now verifies repeated low-bit readback and all four actual FM/PSG mixes. On a Mark III with and without its external FM unit, sweep writes `$00`–`$03` with independent PSG and FM tone sentinels; record D0–D2 readback and which source remains audible. On the integrated 315-5297, correlate D5, D6, and D7 edges with numbered C-Sync pulses and reset phase. Capture no-FM upper-bit fallbacks on named export SMS and Game Gear profiles separately. | <https://www.smspower.org/Development/AudioControlPort> (§ Bits, Mute control, Counter); <https://www.smspower.org/uploads/Development/smstech-20021112.txt> (§7, YM2413 detection) |
| `modes` | `vdp.sprites.parse` | Console | On identified 315-5124, 315-5246, and Game Gear ASICs, sweep a single SAT Y write in CPU T-states across the previous line's active and blanking intervals. Compare slots 0, 7, 8, and 63; switch each between eligible, ineligible, and `$D0` in 192-line mode and use `$D0` as an ordinary Y control in an extended mode where supported. Record the first affected raster line and the `$BF` D6 overflow edge using one status read per trial. Sweep X and tile writes separately to distinguish their fetch window from Y admission. | <https://www.smspower.org/Development/Sprites> (§ Table parsing); <https://www.smspower.org/uploads/Development/msvdp-20021112.txt> (§§4, 10–11) |

#### Deferred standalone controller port B

- `pad:2` and `0xDC:bits` are software routing gaps, not console-only measurements. The documented active-low P2 Up/Down inputs are `$DC` D6/D7; prove their independence from port A and P2 Left/Right/TL/TR on `$DD`, including release and an unconnected controller. Keep standalone port B unrouted pending separately approved host controls. The distinct `$DD` CONT-pin hardware gap remains in the table above. See [SMS Power Peripheral Ports](https://www.smspower.org/Development/PeripheralPorts).

### Watara Supervision (`supervision`)

The [hardware probes](guests/supervision/tools/probes/README.md) are original MIT-licensed test programs. The Python generator contains their source and builds the cartridge images; no built images are checked in. The programs generate controlled stimuli, not hardware results. Record the image name, console and board revision, clock, power supply and unprocessed capture. See the [coverage notes](docs/coverage/supervision/notes.tsv) for the current row status.

#### Stock LCD tone levels (medium, needs hardware)

- Missing: calibrated optical measurements of the four stock LCD tones (`lcd.greys`). Relift covers the digital field codes and displays them as `FF/AA/55/00`; the published scans and photos do not establish the panel's tone transfer.
- Why: an uncalibrated photo or a TV-Link palette cannot establish the stock panel's response.
- Where: `runtime/guests/supervision/machine.c`.
- Verify: use `greys-0.sv` through `greys-3.sv` to rotate the tone codes across physical stripes. Keep calibrated reflectance or linear luminance, dark and light references, both field polarities, lighting, viewing angle and contrast settings.

#### Unmapped reads and register decode (medium, needs hardware)

- Missing: measured reads from `$2030` to `$3FFF` and `$6000` to `$7FFF` (`mem.openbus`). Relift returns its last driven byte for unmapped reads; published notes do not give returned bytes for these windows.
- Why: a fixed read, register alias and data latch can look identical if the observed previous byte never changes.
- Where: `runtime/guests/supervision/machine.c`.
- Verify: run `bus.sv` with and without buttons held. Record its displayed result table and the address, data and timing of the reads, including indexed fixup cycles. Compare the result with the previous driven byte; keep the display and audio DMA state with the capture.

#### LCD fetch stride and wrap (medium, needs hardware)

- Missing: a measured fetch sequence for the `$1FE0` jump, its effect on the next line and wide-mode stride (`lcd.quirk`). Relift models a `$40` jump and uses a `$70` stride at width `$C4` and above. Published wide strides disagree, and a stride measurement alone cannot settle the wrap.
- Why: a wrong fetch address can change both the pixels after the crossing and the start of the next line.
- Where: `runtime/guests/supervision/machine.c`.
- Verify: run the matched low/high `lcd-*.sv` pairs, including no-wrap controls. Keep the data pins, pixel clock, line latch and field boundaries, and recover the addresses on either side of the jump and at the start of each line. Use an address probe where the fetch is not visible on the LCD pins.

#### Analog audio transfer (medium, needs hardware)

- Missing: measured DAC voltage for each code and channel (`snd.analog`). Relift models the digital mixer and scales it to host PCM. Published digital sums do not establish the DAC's voltage curve.
- Why: a recording at the headphone jack includes the downstream amplifier and cannot by itself establish the DAC's offset or step heights.
- Where: `runtime/guests/supervision/sound.c`.
- Verify: run `sound.sv`. Capture the DC-coupled low and high levels for all steps on both channels, the supply voltage and the reference ground. Label any headphone measurements separately and record load and volume.

#### LCD and DMA clock alignment (medium, needs hardware)

- Missing: the clock alignment of the trigger write, LCD read and DMA writes (`dma.phase`). Relift reserves its phase-zero LCD fetch clock. Published descriptions do not align the LCD's slot within the copy group to a measured trigger or fetch edge.
- Why: the same average copy rate can hide different CPU resume times and LCD read positions.
- Where: `runtime/guests/supervision/machine.c`.
- Verify: run `dma-*.sv` with the display enabled and disabled. Use the generator's marker table to identify the trigger and resume instructions. Record the reference and pixel clocks, line boundary, VRAM strobes, trigger, first and last DMA writes and first resumed CPU fetch.

### Neo Geo Pocket (`ngp`)

#### Interrupts inside CPIR and CPDR are inferred, not hardware-confirmed (small, needs hardware)

- Current: relift samples interrupt requests after every round of LDIR, LDDR, CPIR and CPDR. The TLCS-900 user's manual (1994, CPU900-104 and CPU900-105) says so for LDIR and LDDR; its CPIR and CPDR pages are silent, and relift treats them the same by inference. ares takes no interrupt inside any repeat.
- Missing: a hardware result for CPIR and CPDR.
- Why: if the hardware takes no interrupt inside a compare repeat, an interrupt during one returns to the wrong place in relift and pushes a different return address.
- Where: `cpus/tlcs900h/src/lift/mod.rs` (`finish`, the repeat's sync point) and `runtime/cpus/tlcs900h/tlcs900h.c` (`irq_enter`, REP).
- Read first: the LDIR/LDDR/CPIR/CPDR pages of the manual and the departure section of `check/oracle/ares/ngp/README.md`.
- Verify: a homebrew test on a real Neo Geo Pocket Color that starts a long CPIR with a timer interrupt due inside it and records the return address the handler sees. Run the same test in relift.

#### Work RAM that differs from ares and is not traced (medium, needs tracing or hardware)

- Current: in the original 13-cart snapshot run (before missing-boundary rejection was added), 12 carts showed 300 of 300 equal pictures over 300 frames, and thieves 299 (frame 3, an interrupt between LDIR rounds, the documented departure). These work RAM differences have no traced cause yet; all are bytes just under the stack:

  | Cart | First frame | Byte | relift | ares | Note |
  |---|---|---|---|---|---|
  | fractal-demo | 3 | 0x6BF6 | 04 | 00 | 5 of 300 frames differ |
  | menu-v1-2 | 3 | 0x6BFC | 4a | 47 | 75 of 300 frames |
  | pac-man | 8 | 0x6BEA | 82 | 73 | 268 of 300 frames; first matched register difference in frame 4 at INTT1 handler 0xFF2110 (XWA 0x210017 against 0x210018) |
  | invader | 1 | 0x6BEA, 0x6BEB, 0x6BEE, 0x6BEF, 0x6BF2, 0x6BF3 | 5a 9d 53 01 5c 12 | 00 a0 00 00 02 15 | 1 interrupt between repeat rounds |
  | mines | 2 | 0x6BF8 | 67 | 63 | 1 interrupt between repeat rounds |
  | space-invaders | 17 | 0x6BF4 | 20 | 25 | 1 interrupt between repeat rounds |
  | thieves | 1 | 0x6BFA, 0x6BFC | 04, bc | 00, be | 2 interrupts between repeat rounds |

  The interrupt count is a note, not a cause: none of these is attributed until a differential trace shows the write.
- Missing: for each, the instruction and clock at which relift and ares first write a different value, and which side the hardware agrees with.
- Why: matching pictures cannot establish that a pushed value is correct.
- Where: `check/oracle/ares/ngp/parity.py`, `--sync-trace` and `--ram-log` in relift, `ORACLE_TRACE` and `--dump` in the oracle.
- Read first: the parity README and the TLCS-900/H interrupt acceptance in `runtime/cpus/tlcs900h/tlcs900h.c`.
- Verify: a trace that names the first differing write for each row; where the cause is interrupt timing, a hardware run of the same cart that records the stack bytes at the frame.

### Linux (`linux`)

Coordinate with the Linux and x86 work. The corpus runs in CI for both x86 and x86-64. Hosted auto jobs take static and static-PIE builds, including C++ inputs; that job is not a dynamic-link corpus.

#### Linux syscall limits

On Windows, `AF_UNIX` `SOCK_SEQPACKET` supports local socket pairs only. Named sockets and descriptor passing are unsupported.

For `open_tree_attr`, even a zeroed non-null record requires `CAP_SYS_ADMIN`. Mount cloning and attribute changes remain unsupported.

MIPS, PowerPC and RISC-V key calls use guest-local storage only. Fork takes a snapshot, `keyctl` support is partial and there are no request-key upcalls.

Production `io_uring` calls return `ENOSYS`. Shared ring ownership across fork is tested only in Linux test builds, not as a working I/O backend.

#### Restartable sequences (large)

All ten Linux syscall tables leave `rseq` missing. Registration and unregistration return `ENOSYS`, as on Linux without `CONFIG_RSEQ`. The auxiliary vector omits `AT_RSEQ_FEATURE_SIZE` and `AT_RSEQ_ALIGN`, and `membarrier` does not advertise the rseq commands. This lets libraries use their fallback instead of trusting an unsafe per-CPU update.

On Linux a thread registers an area containing `cpu_id_start`, `cpu_id` and a pointer to its active critical section. If preemption, migration or signal delivery interrupts the sequence before commit, the kernel clears `rseq_cs` and redirects execution to the validated abort address. Lifted C can resume after a host scheduling event without entering the guest runtime. Updating CPU numbers at syscall boundaries would let interrupted code commit on the wrong CPU.

Start with `runtime/guests/linux/start.c` and `rseq_is_absent_from_the_syscalls_auxv_and_membarrier` in `runtime/guests/linux/tests/test_linux.c`. Before enabling registration, compare per-thread registration errors, CPU fields and unregistration with native Linux. Force each interruption before and after the commit instruction and verify the guest PC, abort signature and number of completed updates.

#### Descriptor timers

Windows cannot inherit timer descriptors across exec because `hio_exec` in `runtime/guests/linux/hostproc_win.c` returns `-L_ENOSYS`. WASI lacks timerfd creation. The macOS object build and Android kernel path still need runtime checks.

#### Privileged calls and kernel facilities (large)

The syscall numbers below use the ABI names in `docs/coverage/linux`. A refusal test does not establish that a privileged operation works. Test any positive paths against isolated guest resources, not the host system.

| ABI | Syscall numbers | Remaining gap |
| --- | --- | --- |
| `mips-n32` | `6101 syslog`, `6114 setgroups`, `6132 personality`, `6150 vhangup`, `6158 acct`, `6164 reboot`, `6165 sethostname`, `6166 setdomainname`, `6168 init_module`, `6169 delete_module`, `6266 unshare`, `6274 kexec_load`, `6312 finit_module`, `6319 bpf` | Tests cover unprivileged denial, argument checks and repeated personality queries, not privileged success. |
| `mips-n64` | `5101 syslog`, `5114 setgroups`, `5132 personality`, `5150 vhangup`, `5158 acct`, `5164 reboot`, `5165 sethostname`, `5166 setdomainname`, `5168 init_module`, `5169 delete_module`, `5262 unshare`, `5270 kexec_load`, `5307 finit_module`, `5315 bpf` | Tests cover unprivileged denial, argument checks and repeated personality queries, not privileged success. |
| `mips-o32` | `4051 acct`, `4074 sethostname`, `4081 setgroups`, `4088 reboot`, `4103 syslog`, `4111 vhangup`, `4121 setdomainname`, `4128 init_module`, `4129 delete_module`, `4136 personality`, `4303 unshare`, `4311 kexec_load`, `4348 finit_module`, `4355 bpf` | Tests cover unprivileged denial, argument checks and repeated personality queries, not privileged success. |
| `mips-n32` | `6151 pivot_root`, `6160 mount`, `6161 umount2`, `6162 swapon`, `6163 swapoff`, `6172 quotactl`, `6429 move_mount`, `6430 fsopen`, `6431 fsconfig`, `6432 fsmount`, `6433 fspick`, `6442 mount_setattr`, `6443 quotactl_fd` | Tests cover denials and bad arguments, not successful mount, swap or quota changes. |
| `mips-n64` | `5151 pivot_root`, `5160 mount`, `5161 umount2`, `5162 swapon`, `5163 swapoff`, `5172 quotactl`, `5429 move_mount`, `5430 fsopen`, `5431 fsconfig`, `5432 fsmount`, `5433 fspick`, `5442 mount_setattr`, `5443 quotactl_fd` | Tests cover denials and bad arguments, not successful mount, swap or quota changes. |
| `mips-o32` | `4021 mount`, `4022 umount`, `4052 umount2`, `4087 swapon`, `4115 swapoff`, `4131 quotactl`, `4216 pivot_root`, `4429 move_mount`, `4430 fsopen`, `4431 fsconfig`, `4432 fsmount`, `4433 fspick`, `4442 mount_setattr`, `4443 quotactl_fd` | Tests cover denials and bad arguments, not successful mount, swap or quota changes. |
| `arm` | `272 pciconfig_read`, `273 pciconfig_write` | No native Arm oracle. Denied reads store all ones; the guest cannot access host PCI devices. |
| `arm64` | `224 swapon`, `225 swapoff` | Even a privileged guest cannot change host swap devices. |
| `i386` | `87 swapon`, `115 swapoff` | Even a privileged guest cannot change host swap devices. |
| `x86_64` | `167 swapon`, `168 swapoff` | Even a privileged guest cannot change host swap devices. |
| `arm64` | `60 quotactl`, `443 quotactl_fd` | Only queries and syncs reach Linux or Android. XFS queries use host layout and changes return `EPERM`. |
| `i386` | `131 quotactl`, `443 quotactl_fd` | Only queries and syncs reach Linux or Android. XFS queries use host layout and changes return `EPERM`. |
| `x86_64` | `179 quotactl`, `443 quotactl_fd` | Only queries and syncs reach Linux or Android. XFS queries use host layout and changes return `EPERM`. |
| `x86_64` | `336 uprobe` | No kernel trampoline in lifted code. Direct calls return `EPROTO`. |
| `arm64` | `280 bpf` | Argument checks and `EPERM` only. No guest eBPF execution. |
| `i386` | `357 bpf` | Argument checks and `EPERM` only. No guest eBPF execution. |
| `x86_64` | `321 bpf` | Argument checks and `EPERM` only. No guest eBPF execution. |
| `arm64` | `282 userfaultfd`, `447 memfd_secret` | No guest fault delivery or secret pages outside the host direct map. Returns `ENOSYS`. |
| `i386` | `374 userfaultfd`, `447 memfd_secret` | No guest fault delivery or secret pages outside the host direct map. Returns `ENOSYS`. |
| `x86_64` | `323 userfaultfd`, `447 memfd_secret` | No guest fault delivery or secret pages outside the host direct map. Returns `ENOSYS`. |
| `arm64` | `241 perf_event_open` | No guest performance counters. Permission and attribute checks precede the missing PMU response. |
| `i386` | `336 perf_event_open` | No guest performance counters. Permission and attribute checks precede the missing PMU response. |
| `x86_64` | `298 perf_event_open` | No guest performance counters. Permission and attribute checks precede the missing PMU response. |
| `arm64` | `294 kexec_file_load` | Only the host can load a kernel. Returns `EPERM`. |
| `x86_64` | `320 kexec_file_load` | Only the host can load a kernel. Returns `EPERM`. |

#### Guest user and group changes do not restrict host file access (large)

- A lifted program can change its user, group, supplementary groups and file system IDs with calls such as `setfsuid`. The host still opens and creates files with the rights of the user who launched relift. If you start relift as root, a program that drops its privileges can still access host files as root.
- A fix needs a file access layer that enforces the calling guest thread's IDs, groups and capabilities during path lookup, permission checks and file creation, including ownership of new files. It must not change the launcher's credentials.
- Verify: compare access to private files and ownership of new files before and after a privilege drop with native Linux in an isolated test directory.

#### Joining previous or foreign Linux namespaces (medium)

- Missing: `setns` accepts the current namespace through supported descriptors or own pidfds, but a valid descriptor of an older guest mount or UTS namespace returns `EPERM` instead of restoring it. Foreign namespaces and the mount join's root and cwd reset are not modeled.
- Where: `runtime/guests/linux/sys_ns.c` and the guest mount table.
- Verify: compare joining current and older descriptors with native Linux inside a private user and mount namespace; verify filesystem state after a supported join without exporting host namespace IDs.

#### Native AIO host limits (small)

- Host refusal: macOS, Windows, and browser WASI retain the legacy AIO paths, but return `ENOSYS` for the new family quota sysctls. Linux and Android account within the guest process family and expose read-only quota snapshots; the guest cannot change `aio-max-nr`.
- Missing: reads, writes and flushes still run in the submitter. On Linux and Android, completions and teardown wake blocked AIO readers directly, and pending `IOCB_CMD_POLL` can notify eventfd without a reaper. Other hosts retain syscall-driven POLL progress. Partial ring remaps, `io_pgetevents` signal masks, opcode flags and broader teardown parity remain open.
- Where: `runtime/guests/linux/sys_aio.c` and `runtime/guests/linux/fs.c`.

#### More dynamic x86 corpus answers (small each)

- Missing: x86-64 has native expected files for `processes`, `sockets`, `dlopen_lib` and `shared_lib`. The other dynamic-only cases (`cxx_throw_lib`, `iconv_plugins`, `nss_files`) still lack x86-64 expected files, and the dynamic-only set lacks i386 expected files. `coroutines` and `sig_async` use ARM64 registers and need x86 equivalents.
- Why: the static corpus cannot check all the calls between programs, libraries and plugins.
- Where: `guests/linux/guest/corpus`, its recording scripts and `guests/linux/guest/corpus/verify_dyn.sh`.
- Read first: the corpus README's glibc sysroot and native recording setup.
- Verify: record stdout and exit status natively, then compare lifted output in all modes; keep the dynamic job separate from the static slices.

#### x87 results that differ by host CPU (medium)

- Missing: on x86 the runtime calls the host x87 for transcendental instructions. On other hosts it computes them in binary128 software. Neither path promises the result of a specified Intel or AMD model on every host.
- Why: a program that checks the last bits or x87 status can see the wrong result for its guest CPU.
- Where: `runtime/cpus/x86/fp.c`, `cpus/x86/gen/relift.sail`, `relift/tests/emit_x86_fp.rs`.
- Read first: the Intel and AMD known answers and how the runtime sets C1 and the exception flags.
- Verify: run both vendor sets on both x86 vendors and arm64, checking results and status.

#### GDB server for x86 and x86-64 programs (small to medium)

- Missing: `lx_arch_gdb` returns `NULL` for i386 and x86-64; the arm64 path supplies a register description. The x86 programs therefore cannot expose their guest registers to GDB.
- Why: A debugger cannot reliably present the guest's registers or stop at the expected address without its architecture description.
- Where: `runtime/guests/linux/arch_i386.c`, `runtime/guests/linux/arch_x64.c`, `runtime/core/gdbstub.c`.
- Read first: the arm64 register description and `scripts/ci/gdb-linux.sh`.
- Verify: stop and inspect a known guest register and PC, single-step, then continue in an i386 and an x86-64 program.

#### ALSA and netlink for big-endian guests (small to medium)

- Missing: `lx_ioctl` refuses ALSA requests from a big-endian guest with `ENOTTY`; `lx_socket` refuses `AF_NETLINK` with `EAFNOSUPPORT`. These layouts contain host-order words that are not converted yet.
- Why: a PowerPC program that plays through ALSA or lists interfaces through netlink fails at that call.
- Where: `runtime/guests/linux/fs.c`, `runtime/guests/linux/alsa.c`, `runtime/guests/linux/net.c`, `runtime/guests/linux/hostnet_posix.c`, `runtime/guests/linux/gorder.c`.
- Read first: ALSA UAPI layouts and netlink headers and attributes. Start with one request and one message type.
- Verify: run the existing ALSA and netlink cases with big-endian guest data and compare results after conversion. Include a malformed-length case.

#### Full programs using wrapped graphics and audio libraries (large)

- Missing: the LP64 GL/EGL link fix and thunk tests exist. They do not prove a complete x86 program using the libraries at runtime. Add a reproducible program-level case to check the calls, callbacks and state shared across libraries.
- Why: standalone library tests do not cover a whole application's startup, frames or errors.
- Where: `guests/linux/thunkgen/libs`, `runtime/gpuapi/lp64`, `runtime/guests/linux`, `guests/linux/guest/corpus`.
- Read first: the 64-bit GL harness and the corpus's dynamic import setup.
- Verify: lift a program with redistributable test inputs or one you own, check stdout and a frame or sample hash against the native run, and turn each fix into a corpus or layer test.

### Windows (`windows`)

The Windows guest lifts an x86-64 EXE and its own DLLs to PE images. It uses the system DLLs through the Windows loader, or Wine. The Windows corpus checks native results for console programs, callbacks, exceptions and small D3D11 and Vulkan programs.

#### Lifting a managed runtime and its run-time code (large)

- Missing: the PE writer splits large sections and the lifter handles `RET imm16`. The runtime tracks code made executable and has JIT-call and region tests, but tracking is not lifting. A full native-equivalent run of a lifted Mono embedder still needs proof, including guest faults and code produced at run time.
- Why: a managed runtime can cross from lifted code to newly written instructions and back, or use a guest exception to implement a language feature.
- Where: `relift/src/windows.rs`, `guests/windows/guest/src/image.rs`, `runtime/guests/windows`.
- Read first: `guests/windows/guest/corpus/jitcall.c`, `guests/windows/guest/corpus/jitregions.c`, and the guest-JIT and precise-fault designs.
- Verify: compare a test embedder's checksum and fault results with its native run under Wine and Windows; account for every call into generated code without using interpreted guest instructions.

#### Early rejection of oversized PE images (small)

- Missing: the writer splits individual sections over 1 GiB for Wine, but that does not enforce the size the Windows loader accepts for a whole image. Check the whole-image limit on Windows before choosing the diagnostic boundary.
- Why: report the module and size during the build, not after the loader refuses it.
- Where: `guests/windows/guest/src/image.rs` (`split_large` and the output image layout).
- Read first: the Windows PE image-size and alignment rules; distinguish file length from mapped image length.
- Verify: test the boundary with synthetic section layouts, then check a rejected case against Windows and verify that supported split images still load in Wine.

#### Win32 call signatures (medium)

- Missing: the Windows stage reads callback positions only. No runtime call uses the ABI registry. Unknown and unsupported exports lack layouts; variadic tails need call-site types.
- Why: metadata describes a fixed prefix, not the values passed after it.
- Where: `guests/windows/thunkgen/ABI-REGISTRY.md`, `relift/src/windows.rs`.
- Verify: before using a layout for dispatch, compare authored calls with native Windows and reject any unresolved argument types.

#### Direct3D 11 beyond the corpus triangle (large)

- Missing: the triangle proves the basic API path. Programs with guest-owned COM implementations, deferred contexts, flip-model presentation or other graphics and input libraries need their own forwarding and lifetime checks. An unconverted guest callback can still reach the safety net.
- Why: The triangle does not check how a larger program owns or releases its graphics objects.
- Where: `guests/windows/thunkgen`, `runtime/guests/windows/calls.c`, `guests/windows/guest/corpus/d3d11.c`.
- Read first: the Windows callback and COM metadata; tie the first change to a small reproducer rather than an estimate of the method count.
- Verify: add one synthetic COM callback and presentation case at a time, compare with native Windows on the same provider, and require zero safety-net calls for supported paths.

#### MSVC C++ exception tables (medium)

- Missing: landing-pad discovery reads LSDA and `C_SCOPE_TABLE`, not the MSVC C++ exception maps. Forwarding a library's exception routines is not the same as discovering the application's handlers.
- Why: an MSVC-built program may skip a catch or destructor even though the MinGW C++ corpus passes.
- Where: `guests/windows/guest/src/program.rs` (`pads_of`), `core/objfile`, `runtime/guests/windows`.
- Read first: `docs/coverage/windows/notes.tsv` and the existing C++ and SEH corpus.
- Verify: build an MSVC fixture that throws across a DLL boundary and counts catches and destructors. Compare with the native run.

#### Running Windows binaries on a Windows arm64 host (large)

- Missing: the Windows guest accepts x86-64 PE input and produces `x86_64-windows-gnu` output. Its call stubs assume the Windows x64 ABI. A native Windows arm64 host path needs different ABI bridges; a 32-bit PE frontend is separate work.
- Why: A cross-built x86-64 output does not check the arm64 host ABI or its runtime.
- Where: `relift/src/windows.rs`, `guests/windows/guest/src`, `runtime/guests/windows/thunk_x64.S`.
- Read first: the Windows ABI and the arm64 host plan.
- Verify: first run the callback and DLL corpus on native Windows arm64; compare arguments, returns and observable output with native runs.

#### `emit.fp-mxcsr-entry` on Windows (small)

- Missing: Windows builds refuse this opt-in setting because exception handlers have not been checked when entered with guest MXCSR state.
- Why: A caller cannot select the same entry floating-point mode on every supported host.
- Where: `relift/src/build.rs` (`fp_mxcsr_os_refusal`), `runtime/core/crash_win.c`.
- Read first: the floating-point environment section of `docs/abi.md`.
- Verify: a faulting lifted call with a nondefault MXCSR, followed by checking the handler's expected host state and restored guest state. Test on Windows before removing the refusal.

### GameCube (`gc`)

#### Timing for high-level DSP tasks (medium to large)

- Missing: the DSP boot mailbox recognizes some known microcode, and AESND, AX and a second task family have high-level mixers. Their sample and interrupt timing needs more hardware checks. Lifting arbitrary DSP programs is separate.
- Why: an imported program can boot and draw while audio is silent, wrong or out of sync.
- Where: `runtime/guests/gc/dsp.c` (`boot`), `runtime/guests/gc/ax.c`, `runtime/guests/gc/audio.c` and the DSP mailbox tests.
- Read first: YAGCD's DSP and ARAM registers and the GameCube coverage suite list. The suite list predates the current mixer, so check the in-tree tests first.
- Verify: compare a small task's mailbox replies, interrupt times and PCM samples against hardware or the same public fixture in Dolphin.

### Wii

#### IOS devices beyond boot (medium each)

- Missing: the Wii import path uses decrypted partitions and the runtime has Hollywood IPC, disc, NAND, Bluetooth and a limited set of IOS devices. `open_path` answers `NOENT` for other `/dev/*` paths; network configuration is not the IP socket service and the USB path does not provide general USB access.
- Why: a program can get through boot but fail when it opens an IOS device used by a later feature.
- Where: `relift/src/gc/import.rs`, `runtime/guests/gc/hollywood.c`, `runtime/guests/gc/ios.c` (`open_path`), `runtime/guests/gc/wii_bt.c`, `runtime/guests/gc/wii_nand.c`.
- Read first: WiiBrew's IPC and IOS device descriptions and `docs/coverage/gc/suites.tsv`.
- Verify: test one device at a time with an IPC fixture and a permitted Wii homebrew sample. Compare status, data and IRQ ordering; unloaded devices must still return the correct error.

### PlayStation (`ps1`)

#### PlayStation scanline and timer checks on hardware (medium)

- Missing: More console comparisons for PAL, NTSC, interlace and video-driven timer interrupts. The runtime already schedules lines and fields and drives timers from HBlank and the GPU dot clock.
- Why: PAL timing, video-driven timer interrupts and some interlaced behavior can be wrong even when a still frame matches.
- Where: `runtime/guests/ps1/vblank.c`, `runtime/guests/ps1/timers.c`, `runtime/guests/ps1/gpu.c`.
- Read first: The PSX-SPX video and timer sections and `runtime/guests/ps1/tests/test_video_timing.c`.
- Verify: Capture PAL and NTSC retrace and root-counter interrupts on a console, including a field or mode transition, and compare cycle counts rather than pixels alone.

#### CD audio and drive timing (medium)

- Missing: More console coverage for drive-event timing and status, plus end-to-end PCM parity. The runtime already decodes 8-bit XA and the windowed PS-EXE run path sends SPU samples to the host audio sink.
- Why: a disc program can start and display a picture without the right sound or interrupt timing.
- Where: `runtime/guests/ps1/cdrom.c`, `runtime/guests/ps1/cdaudio.c`, `runtime/guests/ps1/spu.c`, and `runtime/guests/ps1/run/ps1main.c`.
- Read first: PSX-SPX and the CD/SPU rows of `docs/coverage/ps1`; use `check/oracle/mednafen` for comparisons, not as a substitute for console timing.
- Verify: Run a synthetic disc and compare its timed commands, status and IRQs with console output. Compare decoded XA samples and check that the lifted program sends those samples to a test audio sink.

#### DMA bus sharing and priority (medium)

- Missing: Arbitration between channels and cycle-level CPU interleaving during DMA. The runtime can pace device-ready transfers and account for the aggregate CPU windows of SyncMode 0 chopping, but it does not model the CPU running from cache or scratchpad during individual bus holds.
- Why: timing-sensitive code can see a different order of DMA completion, CPU work and IRQs.
- Where: `runtime/guests/ps1/dma.c` (`hold_bus`, `try_start`), `runtime/guests/ps1/mem.c` and the R3000A run layer.
- Read first: PSX-SPX's DMA chopping rules and the console logs named in `docs/coverage/ps1/suites.tsv`.
- Verify: Compare a console trace with overlapping channels and a CPU loop in scratchpad. Check transferred words, channel order, CPU progress and completion cycles, not just the existing chopping-delay result.

#### Public PS-EXE corpus in CI (medium)

- Missing: CI does not run a public PS-EXE corpus as lifted executables. The CLI already imports, builds and runs PS-EXE inputs and has synthetic end-to-end tests.
- Why: Public fixtures can check device behavior not exercised by the synthetic CLI tests.
- Where: `guests/ps1/guest/src/program.rs`, `runtime/guests/ps1/run`, `relift/src/guests.rs` and `docs/coverage/ps1/suites.tsv`.
- Read first: the existing PS-EXE and device test runners, and the public suite's license.
- Verify: Pin a suitably licensed public PS-EXE with a recorded console answer. Import, build and run it through the CLI and fail CI on a timeout or wrong output.

### PlayStation 2 (`ps2`)

#### EE graphics, DMA and IOP code (large, several PRs)

- Missing: the test runner lifts and runs EE ELFs with an EE memory map, scratchpad and a high-level kernel. SIF DMA copies buffers for high-level RPC replies; it does not provide a general DMAC, IOP instruction execution or a VIF/GIF/GS graphics pipeline.
- Why: a standalone EE program can print a known answer, but programs that start the IOP or draw through the GS cannot run as on the console.
- Where: `guests/ps2/guest`, `runtime/guests/ps2/ps2.c`, `runtime/guests/ps2/kernel.c`, `cpus/mips`.
- Read first: `guests/ps2/guest/tests/run.rs` and `docs/coverage/ps2/{modes,suites}.tsv`; some CPU and SIF notes there predate the runner.
- Verify: keep the EE arithmetic case exact. Add a console-matched DMA or VIF trace and a small GS frame as separate milestones; check IOP test modules independently.

### PlayStation 3 (`ps3`)

#### LV2, SPU channels and RSX fidelity (large; needs hardware for timing and inferred formats)

- Missing: native PPU and SPU lifting and CLI runs exist, with a limited LV2 and RSX runtime. General MFC queue behavior, SPU mailbox and event timing, additional kernel and library calls, and RSX formats and modes beyond the implemented set are open.
- Why: a correct SDK sample and FIFO flip do not establish DMA ordering, interrupt effects or texture and target behavior outside those cases.
- Where: `runtime/guests/ps3/`, `guests/ps3/guest/` and `relift/tests/e2e_ps3.rs`.
- Read first: the [PlayStation 3 coverage notes](docs/coverage/ps3/notes.tsv), including the inferred texture cases.
- Verify: keep the synthetic native run passing. Add one authored MFC or RSX case at a time; compare raw output, status and event order with an independent answer. Use a console record for disputed timing and format behavior.

### Wii U (`wiiu`)

#### Latte color rounding and interpolation (small once hardware is available)

- Missing: unblended normalized color exports follow the documented AMD rule. The mantissa width, tie behavior and interpolation precision have not been measured on Latte. Blended output uses the host blender and is not a proof of console precision.
- Why: program output can differ in the last color levels, even when the draw looks right.
- Where: `gpus/r700/src/export.rs`, `gpus/r700/src/blend.rs`, `runtime/guests/wiiu/gx2_vk.c`.
- Read first: AMD's R6xx/R7xx color-buffer register reference, the comments in `gpus/r700/src/export.rs`, and the Wii U coverage tables. GX2 already draws the in-tree fixtures.
- Verify: on a console, export uniform floats around half-LSB thresholds in an RGBA8 UNORM strip, with and without `BLEND_FLOAT32`; also capture a vertex-color triangle at known subpixel positions. Add the results to the `relift-gpu-r700` export tests and check the GX2 frame fixtures.

### WebAssembly (`wasm`)

This is the guest that takes `.wasm` inputs. A browser host for other guests is separate.

#### Core spec tests in CI (small to medium)

- Missing: the Wasm guest spec runner accepts converted test scripts, but the selected upstream suite is a manual check. The command and Node worker tests do not replace it.
- Why: instruction semantics can regress without breaking the command smoke tests.
- Where: `guests/wasm/guest/tests/spec.rs`, `docs/coverage/wasm/suites.tsv`, `scripts/ci`.
- Read first: the pinned WebAssembly testsuite and the script-to-JSON runner's supported assertions.
- Verify: run selected upstream scripts with recorded expected results in CI, show a wrong result is detected, and keep each job under 15 minutes.

### macOS (`macos`)

`relift import` accepts arm64 and x86-64 Mach-O executables with the matching player-supplied dyld cache. The BSD and Mach layers answer only part of the OS surface.

#### Mach port rights and messages (large, split by operation)

- Missing: messages between a task's own ports work (`runtime/guests/macos/mach_msg.c`), but vector mach_msg2, vouchers with a disposition and copy-on-write out-of-line memory are not answered, and a legacy-trap send on arm64 is killed whatever SDK the binary was built with (the Mac allows SDK 12 and older).
- Why: Mach-O applications and libraries that exchange messages between threads can get success without a usable receive right or fail at the first real send.
- Where: `runtime/guests/macos/mach_msg.c`, `runtime/guests/macos/mach_space.c` and the macOS layer tests.
- Read first: the Mach trap and MIG coverage tables, then XNU's definitions for the specific rights operations.
- Verify: compare native and lifted tests for allocate, insert, send, receive and release, including invalid destinations and right counts.

#### Fixed mappings above the arm64 Mac guest's 2^39 window (small until a program needs one)

- Missing: the arm64 guest refuses fixed mappings above its 39-bit reservation (`mmap` returns ENOMEM; the Mach VM calls return KERN_NO_SPACE). It does not silently put a mapping somewhere else. The x86-64 guest already uses an address table for its low, nano malloc and shared cache slots.
- Why: a program that needs a valid fixed address above the window cannot use it.
- Where: `runtime/guests/macos/start.c` (`mac_beyond_window`, `mac_map_anon`), `runtime/guests/macos/bsd.c` (`do_mmap`) and `runtime/guests/macos/mac_priv.h` (`MAC_RESERVE_BITS`).
- Read first: how the x86-64 start path uses `rl_vm_slots_init`; do not assume the arm64 mapping needs exactly the same slots.
- Verify: map, write and read at 2^40, and check that an unrepresentable address is still refused rather than moved.

#### The guest's file namespace is the host's (medium, coordinate)

- Missing: apart from its own executable and the redirected shared-cache path, `do_open` uses host paths and descriptors. On a native Mac, metadata calls can go directly to the host; elsewhere the fallback uses the host's mounts plus the cache's synthetic Preboot volume. There is no shared rule for which files a guest should see.
- Why: the guest's view depends on the host's files and mounts. Filtering only `open` would still expose a different view through metadata calls.
- Where: `runtime/guests/macos/bsd.c` (`mac_host_path`, `do_open`, `do_stat`) and `runtime/guests/macos/fs.c` (`volumes`, `mac_getfsstat`, `mac_getattrlist`); agree on the shared design first.
- Read first: absolute, relative and directory-descriptor opens in `runtime/guests/macos/bsd.c`.
- Verify: paths and symlinks outside the agreed namespace are not reachable and mount and attribute queries describe the same view.

---

### 3DO (`3do`)

#### From Opera files to a running AIF (large; hardware comparison later)

- Missing: Opera directories and AIF headers are readable, and the ARM60 frontend exists. There is no executable discovery, guest build or Portfolio machine path. Start with a simple AIF before adding broader Portfolio calls, Madam/Clio, CEL rendering, DSP and control-port input. Compressed AIFs are detected, not expanded.
- Why: Parsing the entry address does not establish the load map, OS contract or device behavior.
- Where: `guests/3do/formats/`, `cpus/arm32/`, `docs/coverage/3do/`.
- Verify: Extract a synthetic Opera file, lift its AIF into C and check a known output and named unsupported call. Test display and audio separately against a reference.

### Nintendo 3DS (`3ds`)

Guest loopback shares the host computer’s loopback and does not isolate guest processes or host services.

#### Program format behavior that needs console evidence

- `ncch.cfa`: [NCCH/CFA](https://3dbrew.org/wiki/NCCH#CFA) describes the non-executable container, not how a standalone archive is associated with a program. With an authorized console test harness and authored companion data only, compare a correctly associated manual or child archive with an absent archive and one with a different content ID or role. Record the open result and the sentinel bytes the caller sees. Do not assume that header recognition establishes binding.
- `cro.aot`: [CRO0](https://3dbrew.org/wiki/CRO0) leaves the purpose of relocation fields `0x120` and `0x130` unresolved. In an authorized console harness with authored modules, record observable load results, patched words, and callbacks for known relocation kinds first, then compare otherwise identical inputs with and without populated `0x120`/`0x130` tables. Do not change or bypass module authorization.

#### Camera context and configuration measurements

The [camera command table](https://3dbrew.org/wiki/Camera_Services) gives the wire format. Use authored homebrew to compare a fresh session before initialization, an initialized session, and the same session after finalization. Record the exact response and whether the previous configuration survives a refused call. SetSize and SetOutputFormat store initialized selections only; capture and the other context operations are not implemented.

- `cam:u:0x0014` (SwitchContext): check selection before initialization, after finalization, and with empty camera masks and out-of-range selectors.
- `cam:u:0x001D` (FlipImage): check the result and state retention for undocumented flip values and empty or out-of-range target masks.
- `cam:u:0x001E` (SetDetailSize): check negative width, height and crop values separately. [3dbrew](https://3dbrew.org/wiki/CAMU:SetDetailSize) documents signed fields; the [Azahar implementation](https://github.com/azahar-emu/azahar/blob/303e667317e0835d6725b4bbde7d26685005edc0/src/core/hle/service/cam/cam.cpp) reads them as unsigned.
- `cam:u:0x0019`–`0x001C` (auto exposure and white balance): record exact reply header, Result and flag before initialization, after initialization and after reinitialization. Compare each single camera against empty and combined selections with conflicting stored flags, and send flag values 2 and `0x100`. Separately measure the exposure and white-balance effect without retaining camera frames.
- `cam:u:0x001F` (SetSize): check the result and state retention for undocumented size values and empty or out-of-range target masks, then verify the image size after starting capture and after finalizing and reinitializing.
- `cam:u:0x0022` (SetEffect): check the result and state retention for undocumented effect values and empty or out-of-range target masks.
- `cam:u:0x0025` (SetOutputFormat): check the result and state retention for undocumented format values and empty or out-of-range target masks, then verify the image format after starting capture and after finalizing and reinitializing.

#### Y2R register and conversion measurements

Use authored guest-memory inputs, without camera or microphone access. Record the SVC transport result separately from the IPC header, service Result, output words and guards.

| IPC row ID | Missing console behavior |
| --- | --- |
| `y2r:u:0x0024, 0x0025` | Read across fresh open, driver init/finalize/reinit and a second authorized session. Write distinct 16-bit weight lanes, then repeat with high-bit/maximum values; capture each raw reply lane and Result plus the following untouched command word. Compare a fixed guarded synthetic input/output with and without each dither mode, using two weight patterns, to establish masking and actual coefficient effects. |
| `y2r:u:0x0009–0x000C` | Capture header/Result and raw readback for 0, 1, 2 and upper bits, before/after init, and compare guest-memory converted pixels over repeated runs of the same synthetic input. Distinguish spatial output position from temporal phase. |
| `y2r:u:0x000D–0x000F` | Observe exact enable readback, event handle copy/reset identity and signal order relative to busy and destination visibility; compare interrupt disabled and enabled. |
| `y2r:u:0x0027, 0x0028, 0x002B, 0x002C` | Record busy and copyout state around idle stop, immediate stop after work starts, repeated initialize/finalize, and two authorized handles. Check whether stop/finalize retain parameters, abort pending writes or signal a live event. |
| `y2r:u:0x0014`–`0x0017`, `0x0019` | Capture raw reply status before any buffers are set, after arming, immediately after start, after destination bytes become visible, and after rearming one plane. Compare each active and inactive plane separately in packed and planar modes, then repeat after stop, restart and driver finalization. |
| `y2r:u:0x0029`, `0x002D` | Capture the effect of each nonzero tail word and validation order for mixed valid and invalid fields. Measure the getter’s exact reply extent, selector, padding and alpha after a preset and a subsequent custom coefficient write; see the [Y2R edge audit](docs/coverage/3ds/Y2R-EDGE-AUDIT.md). |

For `cam:u:0x0016` (white balance), `0x0020` (frame rate), `0x0021` (photo mode), `0x0023` (contrast), `0x0024` (lens correction), and `0x0028` (noise filter), capture the raw reply header and Result for zero and mixed camera selections, high bits in the selector and scalar, and the first value outside the documented range. Compare before initialization and across finalize/reinitialize. With a fixed synthetic target and no retained frames, compare the parameter's actual effect on brightness/color distribution, latency or frame intervals, as applicable, and test whether `0x0016` changes the auto-white-balance flag from `0x001C`.

#### Service lifecycle and error measurements

Use only authored clients. Record request and reply words, event state, and any state change across session close and process exit. The [NDM](https://www.3dbrew.org/wiki/NDM_Services), [PTM](https://www.3dbrew.org/wiki/PTM_Services) and [service manager](https://3dbrew.org/wiki/Services) packet tables do not settle these cases. See also the relift [port](docs/coverage/3ds/SRV-PORTS.md) and [notification](docs/coverage/3ds/SRV-NOTIFICATIONS.md) notes.

| IPC row ID | Missing console behavior |
| --- | --- |
| `ndm:u:0x0001`, `ndm:u:0x0002` | Lock-owner precedence and the result of re-entering or leaving modes without a preceding transition. |
| `ndm:u:0x0004`, `ndm:u:0x0005` | Repeated lock and unmatched unlock by the same PID versus a second PID; release on owner exit. |
| `ndm:u:0x0006`, `ndm:u:0x0007` | Results and effects of empty or invalid masks, unmatched resumes, and overlapping suspensions from distinct PIDs. |
| `ndm:u:0x0008`, `ndm:u:0x0009` | The effect and transition timing of each scheduler flag; unmatched resume and requester exit. |
| `ndm:u:0x000A`, `ndm:u:0x000B`, `ndm:u:0x000D` | Current, target and per-daemon state during a real transition, not just a steady offline state. |
| `ndm:u:0x000E`, `ndm:u:0x000F` | Check the process count against the system count using two clients, and check whether their contributions survive disconnect or exit. |
| `ndm:u:0x0017` | When a MAC filter exists, which state is cleared and which event or error is visible to the caller. |
| `ptm:u:0x0001`, `ptm:u:0x0002`, `ptm:u:0x0003`, `ptm:u:0x0004` | Alarm registration ownership, output and event signaling before and after set/fire/cancel, and effects of closing the registering session. |
| `ptm:u:0x000A`, `ptm:u:0x000F` | Reply fields, mapped buffer access and behavior for empty or short buffers and dates outside the recorded history; no save mutation. |
| `ptm:u:0x000D`, `ptm:u:0x000E` | Accepted mode values, initial mode and persistence across session close; no save mutation. |
| `srv::0x0004`, `srv::0x0007`, `srv::0x0008` | Cross-process name ownership and removal at process death, plus access checks, waiter order and wake results on blocking named-port lookup. |
| `ac:u:0x003E` | Compare self, another client and an absent PID before and after an asynchronous connection; record the result separately from the connected boolean. |
| `ac:u:0x0040` | Determine accepted versions, which requests change with the version and whether the setting persists after all sessions close. |
| `err:f:0x0001` | Compare the reply and terminal state of the documented logged case against a fatal report; distinguish retail and development behavior. |
| `srv::0x000E` | Capture the reply header, Result and boolean on zero/oversized names, interior NUL and access denial; [3ds_sm](https://github.com/TuxSH/3ds_sm/blob/2a402476d3781d062fc069596ac45150ba6b6efd/source/srv.c#L160-L166) leaves the failure boolean indeterminate. Compare successful queries for a built-in service, guest-registered service, named-port-only entry and absent name. |
| `ac:u:0x0004`, `ac:u:0x0005` | With networking disabled, compare valid and invalid events and a canceled attempt; record signal order and the actual connection Result without contacting any peer. |
| `err:f:0x0002` | Check maximum and empty lengths, overwrite and retention at close, and which subsequent reports display the string. Compare 255/256/257 bytes, interior NUL and size/descriptor disagreement; the [Luma replacement](https://github.com/LumaTeam/Luma3DS/blob/78d2a27cc92220bde8365caa48e3291363f2e253/sysmodules/rosalina/source/errdisp.c#L341-L357) does not establish the stock reply. |
| `fs:USER:0x0001`, `fs:USER:File:0x0001`, `fs:USER:Directory:0x0001` | The three [3dbrew Dummy1 pages](https://3dbrew.org/wiki/FS:Dummy1) repeat one account. Capture the literal reply header for all zero and each independently nonzero static buffer, checking input and receive canaries. Test size/descriptor disagreement separately and distinguish kernel rejection from service Result. |
| `fs:USER:0x0803`, `fs:USER:0x0870` | Compare matching valid, invalid and unauthorized lowpaths with OpenArchive; check handle counts before and after CheckArchive and failed OpenFileDirectly. Use read-only authored data. |
| `fs:USER:0x0816`, `fs:USER:0x0819`–`0x0820` | Compare no-media Results and short guarded outputs; read the saved error and log state twice before and after clear. Discard actual device identifiers. |
| `fs:USER:0x0864`, `fs:USER:0x0869` | The [GetNandInfo](https://3dbrew.org/wiki/FS:Obsoleted_4_0_GetNandInfo) and [GetNandEraseCount](https://3dbrew.org/wiki/FS:Obsoleted_4_0_GetNandEraseCount) pages identify Result `0xE0C046F8` but list unidentified output words. Prefill the documented reply span plus a guard; capture the literal header, Result, and changed words on post-4.0 firmware. Separate the obsolete reply from any earlier-firmware behavior. |
| `fs:USER:0x0860`, `fs:USER:0x0868` | For system-save enumeration, use two authored save IDs with distinct upper and lower words; capture element width, count, order and guard for zero, one and two output slots, then compare denied access. For GetMediaType, compare raw Result and word on fresh and initialized sessions with absent metadata and each available launch medium. |
| `fs:USER:0x0872`, `fs:USER:0x0873`, `fs:USER:0x0874`, `fs:USER:0x0877`, `fs:USER:0x0878` | With authored content, capture Results for duplicate, full, missing and invalid media/content entries, fallback when an overlay fails to mount, and lifetime across close and reopen. Confirm request extent for `0878`: its [page](https://3dbrew.org/wiki/FS:UnregisterSpecialTitleContent) lists a fifth input word despite the four-word header. |
| `fs:USER:0x0880`, `fs:USER:0x0881`, `fs:USER:0x0882`, `fs:USER:0x0883`, `fs:USER:0x0884` | Use a synthetic title-tag store to measure duplicate, absent and full Results, list ordering and truncation with an output guard, and persistence across session close and reboot. |
| `fs:USER:0x0886` | Compare raw Result and output word for an authored save with an `updated.dat` file, a same-name directory, a missing file, a missing save and denied access. Repeat on a mismatched title or medium. |
| `y2r:u:*` | The IPC census defines this row as name registration, not all Y2R commands. A 3DS guest can already open it through `srv:`. The [3DS stage](guests/3ds/stage/src/lib.rs) has no WASI runner; prove lookup and session close on that target before counting the registration as portable. |
| `y2r:u:0x002A` | [PingProcess](https://3dbrew.org/wiki/Y2R:PingProcess) names the output byte “Connected Number” without defining the count. Capture the reply header, Result, and byte before initialization, after initialization and finalization, and with a second authorized handle or process; distinguish handle count from initialized clients. |
| `cam:u:0x003F`, `cam:u:0x0041`, `cam:u:0x0043`, `cam:u:0x0044` | The [camera table](https://3dbrew.org/wiki/Camera_Services) gives stub Results but not the literal replies. Capture reply header, Result, written words and guard across initialization and finalization, using zero, one and two for documented flag inputs. For `0043` and `0044`, locate the flag source first because the documented request has no input words. Do not capture frames. |
| `APT:U:0x0051` | Record literal reply header, Result, Exists and guarded output across the three selectors after a direct start, same-title restart, cross-title jump and media change. Compare exact/short descriptors and sizes 0, 0x300, 0x301, 0x1000 and 0x1001 on each firmware limit, then repeat the query to check consumption. |
| `APT:U:0x0055`, `0x0056` | Capture the literal reply header, Result and permission at cold launch and after each documented value 1–3. Compare 0, 4, 0x11 and 0x10000002 for masking or refusal and retention. Repeat through two sessions and across Finalize and restart to identify ownership and reset. No screenshot upload. |
| `APT:U:0x004B` | Compare each documented transition selector at short and exact buffer sizes; record both Results, pending-transition state and repeat behavior. |
| `APT:U:0x0006`, `0x000A` | Capture the literal reply header and all words for a registered foreground app, an inactive ID and a running peer. Compare standalone homebrew and applications launched from distinct media for title, media, loaded and attribute words. Record attr changes on repeated Initialize/Enable and after Finalize. |
| `APT:U:0x0007` | Record the header, Result and applet ID on a fresh session, after each of the parameter and notification events is signaled independently, and after receive, cancel and Finalize. Compare two sessions for ownership and whether the read clears the value. |
| `gsp::Gpu:0x0009` | Capture exact InvalidDataCache Results for zero-length, unmapped and VRAM-crossing spans and an invalid process handle; check that rejected requests leave memory unchanged. |
| `cam:u:0x0001`, `0x0002`, `0x0003`, `0x0005`, `0x0013`, `0x0020`, `0x002A`, `0x0034`, `0x0035` | Compare initialized and fresh sessions for capture and event ordering, cancellation, conflicting contexts, invalid masks or formats, and signed detailed dimensions. Capture raw replies without saving camera frames. |
| `http:C:0x001B`, `http:C:0x0020` | On a local loopback server, force a timeout and a short chunk; separate chunk length from total response availability and verify canaries. |
| `dlp:SRVR:0x0001`, `0x000B`, `0x000F` | Vary the documented inputs independently in an authored local session and record validation order and reply translation/count without joining an outside peer. |
| `boss:U:0x000B`, `0x000E`, `0x0027`, `0x0028`, `0x002D` | Probe absent and initialized synthetic local tasks and records, short outputs, and pagination and canaries at a nonzero start index. |
| `fs:USER:0x085A`, `fs:USER:0x085B` | On a read-only synthetic archive, record the initial priority, literal reply headers and Results for invalid and closed handles, and accepted range using 0, 0x3F, 0x40 and 0xFFFFFFFF. Compare two archive handles and two FS sessions, then close and reopen. Measure whether priority affects ordering on an independently blocked synthetic I/O pair. |
| `fs:USER:File:0x0C01` | [GetAvailable](https://3dbrew.org/wiki/FSFile:GetAvailable) describes a loop over Read. Relift reads an open regular RomFS image from an interior offset and reports the readable count bounded by the requested size. Compare literal header, Result and count for empty files, zero length, requests of 0xFFFFFFFF and 0x100000000 bytes, offsets at and beyond EOF, and closed handles. Repeat with subfile views, a parent shortened during a read, and non-RomFS archives. |
| `fs:USER:File:0x0807` | Write each documented attribute separately on a writable synthetic file and read back with `0x0806`; capture the accepted mask, reserved-bit Result, and persistence through close/reopen. Compare read-only and linked/subfile handles. |
| `fs:USER:0x080F`, `fs:USER:0x0810`, `fs:USER:0x0811`, `fs:USER:0x0845`, `fs:USER:0x0847`, `fs:USER:0x084C`, `fs:USER:0x0856`, `fs:USER:0x0857` | Compare exact Results and metadata for absent, duplicate, open, inaccessible and full authored archives. Check path and quota boundaries, duplicate-data behavior, and compare modern commands with the historical equivalents rather than inferring them from their names. |
| `fs:USER:0x0851`, `fs:USER:0x0852`, `fs:USER:0x0853` | [CreateExtSaveData](https://3dbrew.org/wiki/FS:CreateExtSaveData) documents the 64-bit size limit and links the [medium field in ExtSaveDataInfo](https://3dbrew.org/wiki/Filesystem_services#ExtSaveDataInfo). Relift stores the canonical SD icon and preserves the previous create behavior for unsupported icon forms. Duplicate create leaves the stored icon unchanged, and deletion removes it first. Capture literal replies and guards for absent icons, short and oversized buffers, duplicates, quota enforcement, reserved words, NAND and shared IDs, and deletion while the archive is open. Compare interrupted archive and icon updates. |
| `fs:USER:0x0830`–`fs:USER:0x0836`, `fs:USER:0x083F`, `fs:USER:0x0853`–`fs:USER:0x0855` | Use authored IDs and SMDH bytes to compare legacy versus modern inputs, absent and short icon outputs with guards, block accounting before and after a write, and ordered enumeration with both 4-byte and 8-byte entries, short capacities and missing media. |
| `fs:USER:0x082F`, `fs:USER:0x083A`, `fs:USER:0x083B`, `fs:USER:0x083C`, `fs:USER:0x0846`, `fs:USER:0x084D`, `fs:USER:0x0879` | Compare raw replies for missing, self and other authorized PIDs; for legacy queries compare the same authored content on two available media with an absent-title and short-buffer control. Record the exact written bytes and padding without retaining commercial data, and compare `083C` against `0879` on the same input. |

#### I/O blocks visible to applications (check first)

An ordinary ARM11 application does not inherit a system module's I/O mappings. A [process mapping](https://www.3dbrew.org/wiki/Memory_layout) needs permission in its [extended header](https://www.3dbrew.org/wiki/NCCH/Extended_Header). These are physical bases from the [I/O overview](https://www.3dbrew.org/wiki/IO_Registers), not guest pointers. All remain open in [registers.tsv](docs/coverage/3ds/registers.tsv).

- Not reachable from ARM11: ARM9 only: 0x10000000, 0x10001000, 0x10002000, 0x10003000, 0x10004000, 0x10006000, 0x10008000, 0x10009000, 0x1000A000, 0x1000B000, 0x1000C000, 0x1000D800, 0x10010000, 0x10011000, 0x10012000, 0x10018000.
- Not reachable from applications: Boot11 or Kernel11 DMA: 0x10200000, 0x10206000.
- No ordinary application register path: privileged modules, system buses or legacy mode: 0x10100000, 0x10101000, 0x10110000, 0x10111000, 0x10122000, 0x10140000, 0x10141000, 0x10142000, 0x10143000, 0x10144000, 0x10145000, 0x10160000, 0x10161000, 0x10163000, 0x10164000, 0x10165000, 0x10170000, 0x10171000, 0x10174000, 0x10178000, 0x10201000, 0x1020F000, 0x10300000.
- Owner, mirror or application route unknown: 0x10121000, 0x10123000, 0x10172000, 0x10173000, 0x10175000, 0x10176000, 0x10177000, 0x10204000.
- Service operations only, not raw register access: 0x10102000, 0x10103000, 0x10120000, 0x10130000, 0x10131000, 0x10132000, 0x10146000, 0x10147000, 0x10148000, 0x10162000, 0x10203000, 0x10207000.
- Register requests through gsp::Gpu only; LCD Fill Color and GPU subsets do not establish a whole block: 0x10202000, 0x10400000.

For the service-only group, the routes in address order are Y2R, CSND, camera, three New 3DS MVD blocks, HID, IR GPIO, IR and gyro I2C, microphone, DSP and another New 3DS MVD block. Check the corresponding IPC contract before adding code in `runtime/guests/3ds/`. Test from a client through the service, including readback or output. For the two GSP blocks, exercise HWRegs and check scan-out or GPU effects. A successful service call does not prove raw register semantics.

#### Input and audio service measurements

Use an authorized homebrew client. Record the firmware, model, service name, request and reply words, result, and any changes to mapped bytes or event state. A service unavailable to the client is not evidence of its behavior. Do not start recording by default or simulate a peer from an empty connection. Separate the result of a call from analog quality and interrupt latency.

The [input evidence table](docs/coverage/3ds/INPUT-58.md) gives the missing fact for each input ID below. The [IR service list](https://www.3dbrew.org/wiki/IR_Services) and [Azahar's event getters](https://github.com/azahar-emu/azahar/blob/master/src/core/hle/service/ir/ir_user.cpp) agree on a successful handle reply, not on pre-initialization and teardown errors. Check these independently of radio delivery.

| Service | Commands requiring a console check (hexadecimal, inclusive) |
|---|---|
| `hid:USER` (supervisor calls) | 0001–0009, 000B–0010 |
| `ir:USER` | 0001–001A |
| `ir:rst` | 0002–0009 |
| `ir:u` | 0001–0007, 0009, 000B–000C, 000E, 0010–0012 |

For audio, start with [DSP](https://www.3dbrew.org/wiki/DSP_Services), [CSND](https://www.3dbrew.org/wiki/CSND_Services) and [MIC](https://www.3dbrew.org/wiki/MIC_Services). [libctru](https://github.com/devkitPro/libctru/tree/master/libctru/source/services) supplies client call shapes, not all failure behavior. The [Azahar DSP service](https://github.com/azahar-emu/azahar/blob/master/src/core/hle/service/dsp/dsp_dsp.cpp) does not implement forced routing. Its [microphone service](https://github.com/azahar-emu/azahar/blob/master/src/core/hle/service/mic/mic_u.cpp) names command 10 as a version setter, whereas 3dbrew describes a flag.

Software prerequisites also block four rows below: `dsp::DSP:0x0001` and `dsp::DSP:0x0003` need a shared scheduler for pipe-mode mailbox producers and consumers; `dsp::DSP:0x0018` needs guest-physical provenance outside LINEAR and VRAM; `mic:u:0x000F` needs a virtual shell-state source shared with PTM. The measurements in the table cover the remaining hardware contract, not those missing runtime paths.

| ID | Missing evidence |
|---|---|
| `csnd:SND:0x0004` | Determine the Offset3 direct packet field order and byte count, accepted channel indices, equal-priority behavior, and ordering relative to a pending shared command list. |
| `csnd:SND:0x0003` | Measure noise seed, feedback taps, update rate and restart phase on channels 14–15, and low/high output levels on square channels 8–13. For capture commands 0x100–0x106, check the input route, first sample, wrap or stop behavior, and when the position and completion state become visible. [3dbrew](https://www.3dbrew.org/wiki/CSND_Shared_Memory) gives duty and command fields but not noise feedback, analog level or capture timing. [Azahar](https://github.com/azahar-emu/azahar/blob/master/src/audio_core/csnd.cpp) does not synthesize PSG. |
| `csnd:SND:0x0005` | Compare first and second session masks with system audio active; release one session and repeat to see whether the other session's allocation changes. |
| `csnd:SND:0x000C` | Determine whether reset clears channel and capture leases, queued commands and status bytes, and whether another open session is affected. |
| `dsp::DSP:0x0001` | Measure missing-producer timeout and wakeup on teardown for a blocked mailbox read. |
| `dsp::DSP:0x0003` | Determine full-command wait, cancellation and timeout errors. |
| `dsp::DSP:0x000D` | Record what a write blocked by a full ring returns when the DSP drains it or is unloaded; compare exact-full and partially available writes. |
| `dsp::DSP:0x000E` | Record when an empty or short blocking read completes, whether it transfers a partial buffer, and what unload returns to the waiter. |
| `dsp::DSP:0x0011` | Establish standard startup acknowledgement and error results for mismatched masks and unsupported component layouts before declaring the entire loader covered. |
| `dsp::DSP:0x0005` | Identify FIFO target selector, input descriptor and count units; distinguish a partial write from the full-buffer result. |
| `dsp::DSP:0x0006` | Identify FIFO target selector, output descriptor and count units; distinguish empty/short results, actual count and stalls. |
| `dsp::DSP:0x0018` | Determine accepted aliases and errors for non-linear process pages. |
| `dsp::DSP:0x0019` | Map two virtual aliases to one physical page and identify the returned alias; record the result and reply word for an unmapped physical page. |
| `dsp::DSP:0x001A` | Record I2S1 coefficient order, signed scale, history reset and saturation. |
| `dsp::DSP:0x001B` | Record I2S2 coefficient order, signed scale, history reset and saturation; test whether I2S1 state is independent. |
| `dsp::DSP:0x001C` | Establish EQ coefficient layout, stage order, rounding, saturation and history reset. |
| `dsp::DSP:0x001D` | Check permitted SPI2 read ranges, length encoding, output descriptor, and result and bytes returned on refusal. |
| `dsp::DSP:0x001E` | Check permitted SPI2 write ranges, length encoding, descriptor and refusal result using only documented safe operations. |
| `mic:u:0x0008` | Determine gain mapping and clipping threshold on a known input. |
| `mic:u:0x000C` | Record IIR coefficient layout, fixed-point rounding, saturation and history on restart. |
| `mic:u:0x000D` | Measure clamp transfer curve independently of gain. |
| `mic:u:0x000F` | Check whether closing the shell stops, suspends or preserves a transfer in each mode, and what wakes the event. |
| `mic:u:0x0010` | Resolve version versus inverted zero flag: compare subsequent service behavior for zero and two different nonzero inputs. |
| `dsp::DSP:0x0020` | Compare output on speakers and jack with forcing on and off. Check whether the reported insertion bit changes and what an invalid value returns. |
| `csnd:SND:0x0003` | Establish whether the four bytes at playback-channel status +8 in list command 0x300 contain the current physical sample address, a buffer base, or no written value. Prefill them with a nonzero sentinel and compare idle, mid-buffer, buffer switch and stop. [3dbrew](https://www.3dbrew.org/wiki/CSND_Shared_Memory) describes an address; [Azahar](https://github.com/azahar-emu/azahar/blob/master/src/core/hle/service/csnd/csnd_snd.cpp) writes zero. |

#### New 3DS model and services

- Missing: New Prod and Dev1 CXIs can launch. Dev2 remains unavailable: the [documented NS launch path](https://3dbrew.org/wiki/NCCH/Extended_Header#Flag0) sends type 6 and does not establish a Dev2-to-type-8 mapping. Legacy remains unavailable until its old/modern [LINEAR mapping rule](https://3dbrew.org/wiki/8.0.0-18#FIRM) is settled. Neither Old nor New models CPU or cache timing. The New profile records clock and L2 requests without modeling their timing effects. `qtm:u` remains unavailable. New `mvd:STD` implements only the image-size calculation; decoder commands still lack service-side evidence.
- Partial: [`APT:U` `0x0101` GetTargetPlatform](https://3dbrew.org/wiki/APT:GetTargetPlatform) reports the stock launch profile. On a console the reply is zero when NS has latched bit 8 from [`0x0015` PrepareToStartApplication](https://3dbrew.org/wiki/APT:PrepareToStartApplication); relift does not implement that applet launch path.
- Verify: Keep the authored New and Old discovery tests for the image-size command. See the [New 3DS service notes](docs/coverage/3ds/NEW3DS-SERVICES.md) for the remaining per-command gaps.

#### PICA200 texture, geometry and display edges (large; needs console captures for ordering)

- Missing: 3DSX and NCCH/CXI are read and can feed ARM11 discovery and a running guest. Vulkan rendering already covers ordinary draws, cube sampling and tested point-mode geometry. Projected and shadow textures and gas operations still stop; geometry register and EMIT ordering and display timing are incomplete or unverified.
- Why: A passing draw does not establish register ordering, packed-target precision or display interrupt behavior outside that case.
- Where: `runtime/guests/3ds/pica.c`, `runtime/guests/3ds/lcd.c`, `gpus/pica/`, `relift/tests/e2e_3ds_geometry.rs`.
- Read first: [3DS coverage notes](docs/coverage/3ds/notes.tsv).
- Verify: Use authored command lists to isolate each sampler and geometry mode; compare output and emission order with console captures, and test scanout timing separately from rendered pixels.

#### Service-manager registry scope

- Partial: `srv:` `0x0004` and `0x0007` remove names owned by the foreground program; cross-process ownership rules and process-death cleanup beyond that program are not modeled. `0x0008` uses the foreground program's service access list; retail system-PID exemptions and the blocking-by-name path are not fully verified. Current Luma omits the ACL check, unlike the [original service-manager source](https://github.com/TuxSH/3ds_sm/blob/2a402476d3781d062fc069596ac45150ba6b6efd/source/services.c). See [registry behavior and sources](docs/coverage/3ds/SRV-PORTS.md).

#### Kernel contracts and audio services (medium per group; needs console captures)

- Missing: In-process threads, synchronization, IPC and common services run. Reply/receive ordering, endpoint closure, pulse timers and heap aliases still have unverified edges. CSND and the standard DSP audio pipe cover subsets, not capture or custom DSP behavior.
- Why: A normal client startup does not cover races, failure precedence or audio scheduling. A lifted DSP image gets four DSP instructions per 1024 counted ARM11 instructions on its loading thread. This is a deterministic work budget, not a console clock ratio. Parked or exited owners do not advance that budget; cross-thread timing, pipe waits, and interrupt timing remain unverified.
- Where: `runtime/guests/3ds/svc.c`, `runtime/guests/3ds/ipc.c`, `runtime/guests/3ds/srv_csnd.c`, `runtime/guests/3ds/srv_dsp.c`.
- Read first: [console verification cases](docs/coverage/3ds/NEEDS-HARDWARE.md) and [SVC contracts](docs/coverage/3ds/svc-contracts.md).
- Verify: Record model, firmware, registers and results for each accessible SVC probe. Add isolated audio fixtures for each newly supported operation; keep inaccessible calls as named stops.

#### Console-dependent coverage rows

Use authored, authorized homebrew and record model, firmware, access permissions, request and reply, and observable state. A failed service lookup does not establish the behavior of a privileged request. The 63 raw I/O rows above are on hold, not requested console probes. For kernel and audio/input details see [kernel cases](docs/coverage/3ds/NEEDS-HARDWARE.md), and the service tables. Use the [PICA200 console captures](https://github.com/PabloMK7/pica200-kats/tree/ca6a1988f0406383e8d06238b1fa03f5445536dc) as controls, not as evidence for uncovered combinations.

**PICA200 and display**

- IRQ request words `pica:0x0011`, `pica:0x0012`, `pica:0x0013`, `pica:0x0014`, `pica:0x0015`, `pica:0x0016`, `pica:0x0017`, `pica:0x0018`, `pica:0x0019`, `pica:0x001A`, `pica:0x001B`, `pica:0x001C`, `pica:0x001D`, `pica:0x001E`, `pica:0x001F`: partial, based on [GBATEK alone](https://problemkaputt.de/gbatek-3ds-gpu-internal-registers-finalize-interrupt-registers.htm) (no$gba v3.06 HTML, lines 74158–74217; SHA-256 `919ca0deac2fe11ecc4eda95fd95157772dd72e2ad69fff61bdbaa9fb53121c8`). Azahar cites GBATEK and is not a second hardware source. A console capture would need byte-selective REQ writes and ACK/REQ reads for each word, both mask banks and disabled matches, the relay order across ACK/reassertion and ordinary FINALIZE, and the last executed word around an unaligned autostop. Measure REQ CPU reads during a busy list separately from ACK reads: relift submits synchronously and does not model that stall or CPU/GPU overlap. With only the ordinary four IRQ bytes enabled, relift keeps its existing end-of-list synthetic P3D instead of treating FINALIZE as a command-level autostop. Unlike the old unconditional completion, an executed list in extended mode with no comparison edge does not relay completion P3D (GBATEK lines 74168–74177); a list that did not execute keeps a legacy notification unless the pre-list ACK already signaled. Before GX submission relift clears ACK word 0 as in the source’s setup (line 74211); like an ARM11 ACK write, that can assert or release the comparator (lines 74168–74177). In ordinary compatibility mode GX still delivers one completion event. GX leaves words 1–15 alone and does not ACK after relaying or on a direct MMIO start. A console capture should compare otherwise identical GX and caller-programmed MMIO lists with and without an explicit pre-list ACK(0), measuring REQ(0) and both IRQ_STAT words before launch, at P3D, and after relay.

- `gpuext:0x10400400`, `gpuext:0x10400424`, `gpuext:0x10400500`, `gpuext:0x10400524`: Separate HTotal and VTotal frame dividers at the standard pixel clock; frame-boundary updates only, no per-scanline timing or phase registers.
- `gpuext:0x10400474`, `gpuext:0x10400574`: PDC enable gates scanout and VBlank; the VBlank mask gates only interrupts. Bit 16 (possible output enable), HBlank and error interrupts are not modeled.
- `gpuext:0x10400478`, `gpuext:0x10400578`: Framebuffer selection and write-one acknowledgement of VBlank IRQ status; no FIFO reset, HBlank or error status, or separate current-buffer latch.
- `pica:0x0061`, `pica:0x0062`, `pica:0x0063`, `pica:0x006A`, `pica:0x008B`, `pica:0x00E4`, `pica:0x00E5`, `pica:0x0118`, `pica:0x0120`, `pica:0x0121`, `pica:0x0122`, `pica:0x0123`, `pica:0x0124`, `pica:0x0125`, `pica:0x0126`, `pica:0x0130`: Exact register effect/precision/ordering across documented modes is not established by current captures.
- `pica:0x0080`: 2D, cube and projected sampling, including four-tap projected 2D shadows; shadow mip levels and bias stop.
- `pica:0x0083`, `pica:0x0093`, `pica:0x009B`: Modes 4–7 are handled for nearest RGBA8, nonprojected 2D, level zero with no LOD bias. Modes 4/5 repeat for negative coordinates and clamp to edge/border for nonnegative coordinates; modes 6/7 repeat. The [PICA200 KAT](https://github.com/PabloMK7/pica200-kats/blob/ca6a1988f0406383e8d06238b1fa03f5445536dc/source/tests/t_tex.c#L82-L96) writes these modes on unit 0; the [BSD Zero Clause capture](https://github.com/PabloMK7/pica200-kats/blob/ca6a1988f0406383e8d06238b1fa03f5445536dc/romfs/answers.bin) uses 8×8 tiled ABGR memory with T reversed. With those conventions the rule predicts all 64 nearest wrap combinations exactly. Unit 1 and 2 lifted comparisons use the unit 0 capture as a reference, not independent hardware measurements. Extended-wrap combinations with linear filtering, mipmaps, other formats or projection still stop. A console capture should vary one axis at a time on a nonsquare texture with distinct edge texels and a separate border color; sample on and either side of −1, 0 and +1, then repeat under linear filtering, with mip levels and on each unit.
- `pica:0x00E0`: Combiner buffer updates and fog, not gas accumulation; fog mode 7 stops.
- `pica:0x0100`: Ordinary color operations and RGBA8 shadow maps with identity attenuation. Each shadow triangle flushes and reads back the whole target, so large shadow draws can be slow. Gas accumulation and other shadow states stop. Compare packed bytes after each draw with reversed order, equal depths, and nonzero penumbra slope, against the [opaque and density controls](https://github.com/PabloMK7/pica200-kats/blob/ca6a1988f0406383e8d06238b1fa03f5445536dc/source/tests/t_fragop.c#L192-L224).
- `pica:0x0252`, `pica:0x0254`: geometry subdivision mode: MISC0 = 1 and MISC1 (2 Loop, 3 Catmull-Clark) select the variable-size input layout of the loaded geometry program; what the unit does in that mode with no program loaded is undocumented and not modelled.
- `pica:0x0289`, `pica:0x028B`, `pica:0x028C`: [Pinned point and variable geometry captures](https://github.com/PabloMK7/pica200-kats/blob/ca6a1988f0406383e8d06238b1fa03f5445536dc/source/tests/t_gs.c) (BSD Zero Clause License) contain one 32-by-32 color image per case; console model and register readbacks are not recorded. The point pass and winding replays match the captured silhouette exactly on llvmpipe and RADV with at most one color code of difference. They exercise six inputs in identity order. The relift regression also permutes low inputs; the captures do not distinguish nonidentity permutations or any high input. The variable fan's silhouette also matches, but 250 pixels differ on llvmpipe and 251 on RADV, with a maximum difference of 164 color codes; this does not verify variable-layout color or slot order. Capture a nonidentity map with tagged low and high inputs, then tag each input and output slot in variable and fixed modes with distinct position and color. No fixed-mode result is in the archive.

- Unidentified internal registers still in scope (28 IDs; hexadecimal, inclusive, `pica:0x` prefix): `0000`, `0020`, `0030`, `0034`, `0045–0046`, `005A–005C`, `0069`, `006C`, `008C–008D`, `0090`, `0097–0098`, `00AE`, `011F`, `0148`, `0158`, `0168`, `0178`, `0188`, `0198`, `01A8`, `01B8`, `01D4`, `0243`. A named or observed access is not evidence of a fully modeled effect. The eight `citro3d` texture-lighting padding writes at `0148`, `0158`, `0168`, `0178`, `0188`, `0198`, `01A8`, and `01B8` are still in scope because the zero words are sent to the GPU.
- No use found in the 19 pinned public sources (299 IDs; hexadecimal, inclusive, `pica:0x` prefix): `0001–000F`, `0021–002F`, `0031–0033`, `0035–003F`, `0057`, `0059`, `005D–005F`, `006B`, `0070–007F`, `009F–00A7`, `00B8–00BF`, `00C5–00C7`, `00CD–00CF`, `00D5–00D7`, `00DD–00DF`, `00E7`, `00F5–00F7`, `00FE–00FF`, `0108–010F`, `0119–011A`, `0127–012F`, `0131–013F`, `014C–014F`, `015C–015F`, `016C–016F`, `017C–017F`, `018C–018F`, `019C–019F`, `01AC–01AF`, `01BC–01BF`, `01C1`, `01C7`, `01D3`, `01D5–01D8`, `01DA–01FF`, `022B–022C`, `0230`, `0236–0237`, `023E–0241`, `0246–0249`, `024B–0250`, `0255–025D`, `0260–027F`, `0285–0288`, `028E`, `0299–029A`, `02A4`, `02AE–02AF`, `02B5–02B8`, `02BE`, `02C9–02CA`, `02D4`, `02DE–02DF`, `02E5–02E8`, `02EE`, `02F9–02FA`. These IDs are excluded only from the coverage denominator. They still accept writes as before. This source audit checked direct and computed command writes, including burst slots and sent padding, and did not establish hardware behavior or rule out other software. Restore any ID to coverage when a documented access, public command stream, or reproducible trace shows use.
- Public source revisions searched: [devkitPro/libctru](https://github.com/devkitPro/libctru/tree/b6a148795aa173d5708ddf8352bc6411c1671fad), [devkitPro/citro3d](https://github.com/devkitPro/citro3d/tree/9f21cf7b380ce6f9e01a0420f19f0763e5443ca7), [devkitPro/citro2d](https://github.com/devkitPro/citro2d/tree/147b02aae021da61b1f620446ad2892ecc45411e), [devkitPro/picasso](https://github.com/devkitPro/picasso/tree/d522455ea59cd5cb9219c699b93eb7750039233c), [devkitPro/3ds-examples](https://github.com/devkitPro/3ds-examples/tree/be2001fee08cf8ec7d3366e095e83f6f75da8942), [PabloMK7/pica200-kats](https://github.com/PabloMK7/pica200-kats/tree/ca6a1988f0406383e8d06238b1fa03f5445536dc), [Lectem/3DS_gpu_tests](https://github.com/Lectem/3DS_gpu_tests/tree/5d2079a7f809d285c86ec3c0c9135f940d189543), [aroulin/3ds-gpu-tests](https://github.com/aroulin/3ds-gpu-tests/tree/2d3847b2ff2afc9060d56027c17cdd26a019367d), [yuriks/3ds-gputest](https://github.com/yuriks/3ds-gputest/tree/3f8ff6f7231fc09af9023b4d6eb29509857982d3), [JayFoxRox/3ds-tests](https://github.com/JayFoxRox/3ds-tests/tree/9728f7e2da6c4ff4e4d0f850af9d5f41795235b4), [mikage-emu/hwtests](https://github.com/mikage-emu/hwtests/tree/ce1b80033975ea6382890e7fc7c975758cf86918), [Subv/3ds-homebrew](https://github.com/Subv/3ds-homebrew/tree/178841a7a7bd50d43caca4c2d29fa41b947192b1), [clang194/3ds-gpu-tests](https://github.com/clang194/3ds-gpu-tests/tree/0a48e1df16aa9231991b3a1f3706d70ef807cad8), [smealum/portal3DS](https://github.com/smealum/portal3DS/tree/8e31f00d210fae00d0eadd2dc01352dd05943569), [devkitPro/libctru v0.2.0](https://github.com/devkitPro/libctru/tree/6a195608aaed98a460d88174a3f383eb85c68f09), [devkitPro/libctru v0.4.0](https://github.com/devkitPro/libctru/tree/2a500c2d8f9830ed54feecc36106fb9bb72704a2), [devkitPro/libctru v1.0.0](https://github.com/devkitPro/libctru/tree/d4a24169c5091f48a6dd7a2359dcbdac0afceea6), [devkitPro/libctru v1.4.0](https://github.com/devkitPro/libctru/tree/53c42003f33c55a5af9a64a0c50137068952eeda), [devkitPro/libctru v2.3.1](https://github.com/devkitPro/libctru/tree/8a877e584b645ae66a3d33d07f13141b97046125).
- `pica:0x01D4`: The [pinned lighting KAT](https://github.com/PabloMK7/pica200-kats/blob/ca6a1988f0406383e8d06238b1fa03f5445536dc/source/tests/t_light.c#L1205-L1214) changes 1,012 of 2,048 console pixels when switching from 0 to 1; relift changes none. The reconstructed value-0 replay is byte-identical on llvmpipe and RADV but differs from the console in 523 specular pixels (510 differ by one RGB code, 13 by more; maximum 20, alpha exact). Three adjacent [saw-table captures](https://github.com/PabloMK7/pica200-kats/blob/ca6a1988f0406383e8d06238b1fa03f5445536dc/source/tests/t_light.c#L873-L910) differ by up to 247 codes. Even counting differences around the saw's wrap, median errors are 42 codes for signed N·H, 43 for signed L·N, and 83 for absolute N·H. The lighting lookup behavior is not pixel-exact; the public answers lack the submitted command and vertex bytes. Capture those bytes and raw RGBA8 on a flat single-light quad with constant vertices, then sweep known signed lookup inputs around an index boundary using an index-colored table and a separate fractional-ramp table. That separates index selection, interpolation and final rounding from variation in the inputs. Only after matching the value-0 baseline, compare paired 0/1 captures varying the lighting lookup input, configuration and light orientation one at a time; the existing pair does not settle the register's rule.
- Unidentified external registers (28 IDs; `gpuext:0x` prefix; inclusive ranges step by four): `10400004`, `10400050–10400054`, `10400420`, `10400428`, `10400430–10400438`, `10400444–10400448`, `1040045C`, `10400464`, `10400520`, `10400528`, `10400530–10400538`, `10400544–10400548`, `1040055C`, `10400564`, `10400C14`, `10400C1C`, `10401000`, `10401080`, `104010C0`, `104010D0`, `10401400`. Compare authorized passive read traces at idle and during a fill, transfer, draw, and display update; record address, access width, GPU revision, and phase. A denied read is not a zero-valued register. Do not write undocumented MMIO solely to look for effects.
- `gpuext:0x10400000`: The read-only ID combines [GBATEK’s](https://problemkaputt.de/gbatek.txt) `00010002` with [3dbrew’s New-model bit 2](https://www.3dbrew.org/wiki/GPU/External_Registers). Compare the full word across repeated authorized reads on original and New 3DS to check the remaining bits.
- `gpuext:0x10400030`: Compare authorized status reads on original and New 3DS, at idle and during isolated transfers. Check observed per-bank access and status before and after normal VRAM ownership changes.
- `gpuext:0x10400450`, `gpuext:0x10400550` (vertical) and `gpuext:0x10400454`, `gpuext:0x10400554` (horizontal): [GBATEK H/V registers](https://problemkaputt.de/gbatek.htm#3dsgpuexternalregisterslcdregisters), no$gba v3.06 lines 73786–73832, identifies the axes in this order, reversing the frozen census labels. Relift reads the current 12-bit counts from the guest clock at one pixel per 24 ARM11 ticks, using inclusive totals and resetting each panel on its existing VBlank boundary. It samples new totals at the frame boundary and holds the last pixel if the scheduled relay is late. These are model choices, not confirmed hardware latch or startup timings. A console trace should bracket the first readable position after enable/reset, sample both axes across an entire existing IRQ edge, and time one legal HTotal or VTotal change around the specified H/V latch point while the other panel stays fixed.
- `gpuext:0x10400034`: [GBATEK GPU status](https://problemkaputt.de/gbatek.htm#3dsgpuexternalregisters), no$gba v3.06 lines 73341–73359, identifies IRQ flags, not generic GPU Busy. Bits 26/27/30 mirror fill/transfer ready and bit 31 reflects relift’s masked PICA request/comparator assertion. Bits 28/29 still read zero: GBATEK documents automatic PDC IRQ assertion and clearing, but not the interval in which those global bits assert or clear. Panel-local VBlank delivery and acknowledgement are unchanged. Bits 0/1 and special LCD IRQ modes are not modeled. Measure both flag transitions against H/V and the actual PDC IRQ, including with the relay masked, after panel-local acknowledgement, and with an authorized varied H/V IRQ setup; record unknown bits 0/1 passively.
- `gpuext:0x10400064`, `gpuext:0x10400068`, `gpuext:0x1040006C`: Compare sample counts and FIFO ordering for isolated draws with profiling enabled or disabled, and with the same total interval split into different counts. Record the empty-FIFO result and whether reads pop entries.
- Named LCD timing registers on PDC0/PDC1 (`gpuext:0x10400400`/`gpuext:0x10400500` plus these hexadecimal offsets, stepping by four): `04–1C`, `40`, `4C–54`, `60`. The missing observations are phase, visibility, and when port updates take effect. Trace horizontal/vertical counters and IRQ edges against a known complete frame; compare overscan and active pixels before and after one legal change in blanking. For the already listed HTotal, VTotal, control, and select/status rows, trace changes just before and just after the target edge, keeping the other panel fixed.
- `pica:0x0042`, `pica:0x0044`, `pica:0x006E`, `pica:0x006F`: With viewport width/height held fixed, vary one reciprocal or render-buffer dimension at a time; compare clip edges, interpolation, and end-of-line pixels. Toggle each attribute-clock bit separately for a shader known to emit that attribute, recording stale versus zero versus absent values at draw boundaries.
- `pica:0x0047–0x004B`: The user plane clips vertices with proved `W=1`; an unproved `W` stops. The [recorded 32×32 XY and Z masks](https://github.com/PabloMK7/pica200-kats/blob/ca6a1988f0406383e8d06238b1fa03f5445536dc/source/tests/t_raster.c#L90-L104) follow `A*x + B*y + C*z + D >= 0`. The diagonal has 32 pixel centers exactly on the plane; the console clears 24 in a repeating three-of-four pattern. The unclipped gradient differs by up to one color code. No capture establishes what happens when the effective plane changes with vertices still retained in a strip or fan. Compare enable/disable and coefficient changes, including change-and-revert between split submissions, with identical geometry and a restart control. Until then the next continuation stops by name; a stable plane checks the assembled vertices, including those retained from the earlier submission.
- `pica:0x0058`: [Recorded direct lists, strips and fans](https://github.com/PabloMK7/pica200-kats/blob/ca6a1988f0406383e8d06238b1fa03f5445536dc/source/tests/t_raster.c#L319-L356) use the final vertex's primary color and alpha. Bit 8 alone leaves color interpolated. Texture coordinates stay interpolated in the relift texture control. Two distinct gaps remain in the captured raster cases:
  - The indexed list replay disagreed at 508 pixels, including four entire triangle interiors. It is not known whether indexed triangle assembly changes the order or flat shading selects a different corner. Compare individually tagged corners in single and consecutive indexed triangles with reordered indices and a smooth-shaded control; record both submitted corner order and interior colors. Flat indexed triangle lists stop rather than returning known-wrong colors.
  - Shared-edge ownership differs at eight samples on `x+y=31` in the 32-by-32 list and at `(2,14)` and `(11,15)` in the fan, in framebuffer coordinates. Compare distinct solid colors on adjacent triangles with the shared edge on and just off pixel centers, then invert draw order and winding independently to identify the raster tie rule. The strip capture matches exactly.
  - The geometry shader combination also stops. Measure emitted triangles with distinct corner colors and alpha, changing both output stream order and register state across draws.
- `pica:0x0060`: Place a patterned mask over pixel centers and translate by one pixel to identify the mask origin and repetition.
- `pica:0x0111`: Compare an in-list write at `0111` against the documented `0110` and a no-flush control. Use the render target as a texture later in the same list and check which pixels and depth become visible.
- `pica:0x025F`: [GBATEK no$gba v3.06, lines 74237–74245](https://problemkaputt.de/gbatek.htm#3dsgpuinternalregistersgeometrypipelineregisters) reports any value restarts an active strip or fan and is readable; [citro3d](https://github.com/devkitPro/citro3d/blob/9f21cf7b380ce6f9e01a0420f19f0763e5443ca7/source/drawArrays.c#L8-L9) breaks the primitive before a draw. Relift handles effective zero/nonzero writes and retains masked values in the command state. Direct strip/fan draws with an unchanged vertex shader and uniforms retain the previous vertices. When the vertex program or its uniform block changes, including depth mapping or a uniform not shown to be unused, relift discards the retained vertices and keeps drawing complete new primitives as before. Continuity across a vertex-state change is unverified; no new stop is raised. A console trace should use tagged vertices and a split before and after the second and third submissions, compare immediate, array, indexed, and geometry-stage feeds, and capture both triangle order/winding and framebuffer visibility around restart, flush, and a command-list boundary. Repeat with zero, nonzero, and byte-masked writes and read `1040197C` before and after each through the authorized CPU path. To distinguish retained shaded outputs from raw input or a cache flush, change one uniform or shader after the split, leaving vertex data fixed, and compare the next triangle with a no-restart control.
- `pica:0x022D`, `pica:0x0231`, `pica:0x0242`, `pica:0x0245`, `pica:0x0251`, `pica:0x0253`, `pica:0x028F`, `pica:0x02B9`, `pica:0x02BF`: Compare two draws with tagged vertices/outputs and a changed shader upload or primitive restart between them, varying these registers independently. Capture the second shader's input/output masks, cache reuse, primitive boundaries and last shader selected on the next draw. For the already listed subdivision/permutation registers, compare point, fixed and variable geometry with distinguishable EMIT slots and with or without a geometry program.
- A fresh CLEAR with TEST1 enabled gates one triangle with constant mapped Z (Z buffering with zero scale, or equal vertex Z moved directly at unit W with scale −1 and offset 0), D24S8 writes and ordinary depth ALWAYS. The clear and depth must differ by at least 0x2000 depth units. In PabloMK7/pica200-kats ca6a1988f0406383e8d06238b1fa03f5445536dc, source/tests/t_raster.c:486–503 and romfs/answers.bin show the same decisions for GE/GT and LE/LT away from the transition; the LT probe still passes one 0x1000 step above the clear. The enable and clear probes with only TEST1 match both gates on, not both off. Compare closer depths, nonconstant triangles and retained tiles across draws on hardware, including the clear lost after disabling TEST1 at lines 545–547. These still stop rather than substituting ordinary depth. For the listed texture/shadow/gas registers, compare the four-tap projected shadow controls at varying divisors and texture boundaries on hardware, then isolate lighting, accumulation and feedback in the otherwise already working unlit gas controls. Compare color, alpha and depth; the unlit or orthographic answers alone do not settle the unimplemented combinations.

**PICA VSH2: documented access types, unverified bank behavior**

All 25 IDs below remain missing. The one source for the labels and access types is [GBATEK, no$gba v3.06 HTML](https://problemkaputt.de/gbatek.htm#3dsgpuinternalregistersshaderregisters), snapshot SHA-256 `919ca0deac2fe11ecc4eda95fd95157772dd72e2ad69fff61bdbaa9fb53121c8`, lines 73258–73271, 74554–74762 and 76243–76358. The detailed descriptions group GSH, VSH, VSH2 and VSH3 under shared headings but do not establish when the second bank is selected or what consumes its state. The names in this table are identifiers from that source, not implemented semantics. No reuse license verified; the source is used for facts only. [3dbrew revision 24503](https://www.3dbrew.org/w/index.php?title=GPU/Internal_Registers&oldid=24503#Unknown_registers_(0x2E0-0x2FF)) lists this range as unknown; it neither independently confirms access types nor contradicts them.

No attributable command stream from public software was found. The search covered named references and numeric PICA IDs/MMIO addresses in libctru `b6a148795aa173d5708ddf8352bc6411c1671fad`, citro3d `9f21cf7b380ce6f9e01a0420f19f0763e5443ca7`, 3ds-examples `be2001fee08cf8ec7d3366e095e83f6f75da8942` and PICA200 KATs `ca6a1988f0406383e8d06238b1fa03f5445536dc`. [libctru lists numeric placeholders](https://github.com/devkitPro/libctru/blob/b6a148795aa173d5708ddf8352bc6411c1671fad/libctru/include/3ds/gpu/registers.h#L733-L766), not writes. This search does not rule out indirect or unpublished writes. Do not supply new register values to a console on the strength of this table.

A useful existing hardware capture would identify the model, preserve the complete known-working list and MMIO setup, show CPU-visible readback separately from command-list writes, and distinguish VSH2 from the ordinary VSH, GSH and VSH3 banks. It needs a matching ordinary-shader control showing the same inputs. For each ID it would also need the observation listed below. `W / zero` means write-only with zero reported on CPU reads; a zero read does not establish that a write is inert.

| PICA ID | GBATEK label (without `GPUREG_VSH2_`) | Access | Distinguishing capture needed |
| --- | --- | --- | --- |
| `pica:0x02E0` | `BOOLUNIFORM` | R/W | Readback by bit and a branch witness driven by the VSH2 boolean, with the ordinary VSH boolean held constant. |
| `pica:0x02E1` | `INTUNIFORM_I0` | R/W | Readback and an execution witness distinguishing integer slot I0 from I1–I3. |
| `pica:0x02E2` | `INTUNIFORM_I1` | R/W | Readback and an execution witness distinguishing integer slot I1 from I0, I2 and I3. |
| `pica:0x02E3` | `INTUNIFORM_I2` | R/W | Readback and an execution witness distinguishing integer slot I2 from I0, I1 and I3. |
| `pica:0x02E4` | `INTUNIFORM_I3` | R/W | Readback and an execution witness distinguishing integer slot I3 from I0–I2. |
| `pica:0x02E9` | `INPUTBUFFER_CONFIG` | R/W | Readback and which shader inputs or invocation conditions change at each implicated bit. |
| `pica:0x02EA` | `ENTRYPOINT` | R/W | Readback and which independently identifiable instruction sequence executes. |
| `pica:0x02EB` | `ATTR_PERMUTATION_LOW` | R/W | Readback and distinct inputs routed or not routed by the low mapping word. |
| `pica:0x02EC` | `ATTR_PERMUTATION_HIGH` | R/W | Readback and distinct inputs routed or not routed by the high word, including whether those inputs exist in this bank. |
| `pica:0x02ED` | `OUTMAP_MASK` | R/W | Readback and distinct outputs retained or suppressed when this mask changes. |
| `pica:0x02EF` | `CODETRANSFER_END` | W / zero | Read-zero confirmation and whether the same uploaded code becomes executable or changes visibility at this write. |
| `pica:0x02F0` | `FLOATUNIFORM_INDEX` | W / zero | Read-zero confirmation and which destination and packing mode subsequent writes use. |
| `pica:0x02F1` | `FLOATUNIFORM_DATA0` | W / zero | Read-zero confirmation and which uniform receives a distinguishable write to port 0, including index advancement. |
| `pica:0x02F2` | `FLOATUNIFORM_DATA1` | W / zero | Read-zero confirmation and which uniform receives a distinguishable write to port 1, including index advancement. |
| `pica:0x02F3` | `FLOATUNIFORM_DATA2` | W / zero | Read-zero confirmation and which uniform receives a distinguishable write to port 2, including index advancement. |
| `pica:0x02F4` | `FLOATUNIFORM_DATA3` | W / zero | Read-zero confirmation and which uniform receives a distinguishable write to port 3, including index advancement. |
| `pica:0x02F5` | `FLOATUNIFORM_DATA4` | W / zero | Read-zero confirmation and which uniform receives a distinguishable write to port 4, including index advancement. |
| `pica:0x02F6` | `FLOATUNIFORM_DATA5` | W / zero | Read-zero confirmation and which uniform receives a distinguishable write to port 5, including index advancement. |
| `pica:0x02F7` | `FLOATUNIFORM_DATA6` | W / zero | Read-zero confirmation and which uniform receives a distinguishable write to port 6, including index advancement. |
| `pica:0x02F8` | `FLOATUNIFORM_DATA7` | W / zero | Read-zero confirmation and which uniform receives a distinguishable write to port 7, including index advancement. |
| `pica:0x02FB` | `CODETRANSFER_INDEX` | W / zero | Read-zero confirmation and the destination offset/unit of the next identifiable instruction. |
| `pica:0x02FC` | `CODETRANSFER_DATA0` | W / zero | Read-zero confirmation and the execution position of a distinguishable instruction from port 0. |
| `pica:0x02FD` | `CODETRANSFER_DATA1` | W / zero | Read-zero confirmation and the execution position of a distinguishable instruction from port 1. |
| `pica:0x02FE` | `CODETRANSFER_DATA2` | W / zero | Read-zero confirmation and the execution position of a distinguishable instruction from port 2. |
| `pica:0x02FF` | `CODETRANSFER_DATA3` | W / zero | Read-zero confirmation and the execution position of a distinguishable instruction from port 3. |

**Service requests**

- `APT:U:0x002B`: Check the pending-mailbox result, origin-slot selection, and state left by a repeated or abandoned HOME prepare. This is a named stop on an explicit guest request; relift's host menu does not send it.
- `APT:U:0x000C`: For a foreground-to-HOME capture request, record the response command, sender, byte count, handle descriptor and lifetime. Compare an absent destination and an occupied mailbox, including notification and retained state.
- `APT:U:0x0040`: Compare exact replies and retained capture bytes at lengths 0, 1, 31, 32 and 33 and after a new prepare. [3dbrew](https://3dbrew.org/wiki/APT:SendCaptureBufferInfo) describes a capped copy; [Azahar](https://github.com/azahar-emu/azahar/blob/303e667317e0835d6725b4bbde7d26685005edc0/src/core/hle/service/apt/apt.cpp#L1095-L1107) requires a full structure.
- `APT:U:0x002C`: Compare the result and retained state with no prepare, an aborted prepare and a successful handoff. Record wake-by-pause sender, payload and handle on return, and the ordering of cancel versus order-to-close when the suspended application is closed.
- `APT:U:0x0002`: Check event identity and pending signals or parameters through Finalize then Initialize, and exact occupied-slot and invalid-attribute results.
- `APT:U:0x000D`: Measure original versus copied length and output bytes on a short receive, ownership and consumption when output fails, and exact empty-mailbox and wrong-recipient replies.
- `APT:U:0x000E`: Compare the handle descriptor and lifetime across two glances then a receive. Record exact short/empty/wrong-recipient replies and whether a failed output consumes DSP signals 8/9.
- `cfg:u:0x0001`: Check authorized block IDs, sizes and read permissions. For an absent, denied or wrong-size block, record the exact result and whether the destination changes.
- `fs:USER:0x080C`: Check exact unknown-archive, invalid lowpath, caller-permission and absent-media results, including reply words and whether a handle is published on failure. Use read-only authored fixtures; no save changes.
- `gsp::Gpu:0x0008`: Check zero-byte, unmapped and crossing linear spans and distinguish invalid, wrong-kind and foreign-process handles, recording exact result precedence.
- `ndm:u:0x0001`: Check lock-owner arbitration, daemon changes and exact results for an invalid mode, repeated entry and competing PID.
- `ndm:u:0x0002`: Check owner release and daemon-resume order, and exact no-owner, non-owner, locked and repeated-leave results.

- `srv::0x000C`, `srv::0x000D`: Measure semaphore saturation when notifications have been removed without consuming wait permits, including the returned recipient count for `0x000D`. See [SRV notifications](docs/coverage/3ds/SRV-NOTIFICATIONS.md).

- `csnd:SND:0x0003`: Check playback status +8 with a nonzero sentinel across idle, mid-buffer, buffer switch and stop. Measure PSG noise seed/taps/rate/restart phase, square levels and capture input route, first sample, wrap/stop, cursor and completion as separate tests (see table above).
- `csnd:SND:0x0004`: Determine Offset3 packet field order and size, channel bounds, equal-priority behavior and ordering relative to a pending shared list.
- `csnd:SND:0x0005`: Compare first and second session masks with system audio active; test the effect of release on both clients.
- `csnd:SND:0x000C`: Determine whether reset clears channel/capture leases and queued lists/status, including any effect on another session.
- `dsp::DSP:0x0005`: Identify FIFO target selector, input descriptor and count units; distinguish partial write from the full-buffer result.
- `dsp::DSP:0x0006`: Identify FIFO target selector, output descriptor and count units; distinguish empty/short results, actual count and stalls.
- `dsp::DSP:0x0007`, `0x0017`: Measure zero, masked and unmasked edges and pending state on a controlled component. The IPC preset is not the ARM-facing APBP reply mask; their effect on actual interrupt order is unverified.
- `dsp::DSP:0x000D`: Establish per-channel transforms and the result, mutation and blocking behavior when the ARM-to-DSP ring is full.
- `dsp::DSP:0x000E`: Measure empty and short reads, progress while the loading thread waits, and cancellation on unload or close.
- `dsp::DSP:0x000F`, `0x0010`: Peer 0 uses the live DSP-to-ARM ring; in this model a short `0x0010` request returns zero without consuming bytes. Measure the shortage contract and peer 1 separately.
- `dsp::DSP:0x0015`: The model consumes Reply2 plus semaphore bit `0x8000` for both timed and demand-driven pipe notifications; only a nonzero even slot signals its registered type-2 event. Measure odd-slot routing, reply-mask effects and real IRQ order on console. Debug slot 0 does not drain or acknowledge the debug ring here; [Azahar LLE](https://github.com/azahar-emu/azahar/blob/9da999015940673ff7f7148f5181c907c863589c/src/audio_core/lle/lle.cpp#L646-L663) is the only identified source for drain/discard. Measure the debug cursor and acknowledgement when empty, partially full and full. A full debug ring can stall an authored producer; synchronous demand reports the existing instruction-budget stop, not a successful drain. Other interrupt sources, registration precedence and teardown remain open. A caller that relied on the former odd/debug signal must use a bounded wait; an indefinite wait on either event is not guaranteed to wake.
- `dsp::DSP:0x0019`: Identify the selected virtual alias for a physical page mapped twice, and the result/reply for an unmapped physical page.
- `dsp::DSP:0x001A`: Record I2S1 coefficient order, signed scale, history reset and saturation.
- `dsp::DSP:0x001B`: Record I2S2 coefficient order, signed scale, history reset and saturation; test independence of I2S1 state.
- `dsp::DSP:0x001C`: Establish EQ coefficient layout, stage order, rounding, saturation and history reset.
- `dsp::DSP:0x001D`: Check permitted SPI2 read ranges, length encoding, output descriptor, and result and bytes returned on refusal.
- `dsp::DSP:0x001E`: Check permitted SPI2 write ranges, length encoding, descriptor and refusal result using only documented safe operations.
- `dsp::DSP:0x0020`: Compare output on speakers and jack with forcing on and off. Check whether the reported insertion bit changes and what an invalid value returns.
- `hid:USER:0x0001`: Does the service ignore, sign-extend or reject high halves? CFG stores s16, not evidence of IPC narrowing.
- `hid:USER:0x0002`: Which CFG copy is reloaded? Check result with no calibration and whether an active contact changes immediately.
- `hid:USER:0x0003`, `hid:USER:0x0004`, `hid:USER:0x0005`, `hid:USER:0x0006`, `hid:USER:0x0007`, `hid:USER:0x0008`, `hid:USER:0x0009`, `hid:USER:0x000F`, `hid:USER:0x0010`: No operation identified. Establish the accepted header, reply and state change; do not infer it from adjacent IDs.
- `hid:USER:0x000B`: Determine arguments, initial accumulator state and repeated-start error.
- `hid:USER:0x000C`: Confirm whether this ends calibration and whether stopping without a start commits or discards data.
- `hid:USER:0x000D`: Confirm setter, coefficient order and invalid-range result.
- `hid:USER:0x000E`: Record returned coefficient widths, units and state before calibration.
- `ir:USER:0x0001`: Check non-shared buffer ownership and duplicate-init error, including failure before publication.
- `ir:USER:0x0002`: Does a pending connection signal before teardown? Check repeated finalize and event lifetime.
- `ir:USER:0x0003`: Does clearing RX discard a partially received packet and reset the receive error?.
- `ir:USER:0x0004`: Does clearing TX cancel the active packet, queued packets or both? Check completion signal.
- `ir:USER:0x0005`: Record timeout and event order without a peer, including cancellation.
- `ir:USER:0x0006`: Determine which device IDs can fail synchronously and how failed attempts update trying status.
- `ir:USER:0x0007`: Establish scan order, timeout, role selection and cancellation reply.
- `ir:USER:0x0008`: Establish accepted roles and how no match is distinguished from a pending request.
- `ir:USER:0x0009`: Check idle disconnect result and which status bytes and events change on failure.
- `ir:USER:0x000A`: Compare the copied receive handle before init and after finalize. Does identity survive a session change?.
- `ir:USER:0x000B`: Test send handle retrieval outside initialization and signal retention across a failed send.
- `ir:USER:0x000C`: Check pre-init status handle and whether an unsuccessful connection attempt signals it.
- `ir:USER:0x000D`: Distinguish no connection from TX queue full; check result and whether either signals completion.
- `ir:USER:0x000E`: Verify mapped-buffer release and returned descriptor on a large failed send.
- `ir:USER:0x000F`: Establish output descriptor, actual length field and empty queue result.
- `ir:USER:0x0010`: Check mapped output on short buffers and whether truncation consumes the packet.
- `ir:USER:0x0011`: Is RX error returned as result or payload, and does reading clear it?.
- `ir:USER:0x0012`: Is TX error returned as result or payload, and does reading clear it?.
- `ir:USER:0x0013`: Verify status width and idle, connecting and failed codes against shared byte changes.
- `ir:USER:0x0014`: Check trying-state value after timeout and whether a query clears it.
- `ir:USER:0x0015`: Identify RX free/used word order and whether descriptor storage counts.
- `ir:USER:0x0016`: Identify TX free/used units and treatment of an in-flight send.
- `ir:USER:0x0017`: Record disconnected role value and which transition changes it.
- `ir:USER:0x0018`: Check invalid packet counts and block permissions, partial initialization and shared ownership on failure.
- `ir:USER:0x0019`: Distinguish count from index with two queued packets. Verify empty and excessive-release results.
- `ir:USER:0x001A`: Identify when a changed ID affects outgoing frames and whether connected changes fail.
- `ir:rst:0x0002`: Check raw ring samples and C-stick PAD flags against calibrated readings, separate event timing from packet shape, and record exact invalid-period and repeated-initialize results and effects.
- `ir:rst:0x0003`: Check pending samples and event state at shutdown, power and calibration state on restart, and exact pre-initialize and repeated-shutdown results separately from power-off delay.
- `ir:rst:0x0004`: Identify source of returned byte and behavior when its backing record is missing.
- `ir:rst:0x0005`: Identify state byte and transition that changes it.
- `ir:rst:0x0006`: Identify packed pair, byte order and reset values.
- `ir:rst:0x0007`: Establish C-stick parameters, valid ranges, result on invalid input and persistence.
- `ir:rst:0x0008`: Identify effects of the two bytes and whether the operation commits calibration.
- `ir:rst:0x0009`: Determine which saved or current pair is returned and in which reply words.
- `ir:u:0x0001`: Measure duplicate initialization, unavailable transceiver and wake-up failure results.
- `ir:u:0x0002`: Check outstanding transfers and retained event state after shutdown or power failure.
- `ir:u:0x0003`: Determine when hardware accepts a second send and what happens if cancelled before drain.
- `ir:u:0x0004`: Does waiting for TX during RX return Ready, block or cancel? Record result.
- `ir:u:0x0005`: Check nonzero variable-length mode, minimum accepted length and termination on a short burst.
- `ir:u:0x0006`: Check wait during TX and count returned on cancellation of a partial receive.
- `ir:u:0x0007`: Does the count advance per byte or completed frame? Check reset and rollover.
- `ir:u:0x0009`: Establish invalid divisor and active-transfer rate-change errors, including hardware refusal.
- `ir:u:0x000B`: Measure transmit latch cutoff and whether a second write rearms it.
- `ir:u:0x000C`: Confirm receive polarity with an independent light source and whether the bit is latched.
- `ir:u:0x000E`: Verify which receive boundary signals, and signal state after cancel and retry.
- `ir:u:0x0010`: Check fault bit meanings and whether a read clears sleep interruption.
- `ir:u:0x0011`: Determine invalid mode result and IER changes on real sleep entry during a transfer.
- `ir:u:0x0012`: Determine invalid state result and whether waking restores an interrupted operation.
- `mic:u:0x0008`: Determine gain mapping and clipping threshold on a known input.
- `mic:u:0x000C`: Record fixed-point IIR rounding, saturation and history on restart.
- `mic:u:0x000D`: Measure clamp transfer curve independently of gain.
- `mic:u:0x0010`: Resolve version versus inverted zero flag: compare subsequent service behavior for zero and two different nonzero inputs.

**Kernel calls**

- `0x0D`, `0x0F`: Old 3DS initial thread core settings only; non-full affinity counts or invalid buffers stop; mutation and New 3DS core settings are not modelled.
- `0x13`, `0x14`: recursive ownership, release and waiting-thread priority donation are implemented; exact hardware resource-limit and invalid-state results remain unverified.
- `0x17`, `0x18`, `0x19`, `0x1A`, `0x1B`: event and timer lifecycle is implemented; pulse event semantics and precise hardware timing are unverified.
- `0x2D`: connects to srv: or a guest-created named port in the same relift process; unknown ports stop with a report.
- `0x32`, `0x4F`: guest IPC supports queued sessions, handle/PID and static translation, private single-page fragments and full pages with optional partial edges from a live mapped backing; unbacked whole pages, stale writeback ranges, cross-backing buffers, unmatched replies and PXI stop.
- `0x33`, `0x34`, `0x7D`: current process only; special and exited-thread reopen cases and full per-page flags are not modelled.
- `0x3E`, `0x66`, `0x71`, `0x72`: Exact argument/result and firmware/permission matrix remain unverified.
- `0x47`, `0x48`, `0x4A`: private and named in-process ports, bounded session queue and accept; malformed and closed-port edge cases are partial.
- `0x49`: paired in-process guest session handles, one synchronous request in flight.
- `0x65`: bounded enumeration of the current application process only; no system or additional application processes.
- `0x70`: R/RW private heap protection and single-threaded non-executable heap alias map/unmap through a real current-process handle; other cases stop.

### Atari 2600 (`a2600`)

#### Cartridge-to-console build (large; hardware comparison later)

- Missing: The format tool classifies `.a26` and `.bin` bankswitch schemes, and TIA video, TIA audio and RIOT have separate runtime code. There is no build path that lifts and runs a cartridge. Scheme detection, including detect-only DPC, is not mapper execution.
- Why: The 6507's bus accesses, bank changes and TIA writes must be ordered against the same scanline clock.
- Where: `guests/a2600/formats/`, `runtime/guests/a2600/`.
- Verify: Run `make -C runtime test-a2600`; then lift an authored fixed-bank ROM and a banked ROM and compare scanline, audio, RIOT timer and bank-switch traces with a reference.

### Atari 5200 (`a5200`)

#### First runnable cartridge (large; hardware not needed for first fixture)

- Missing: The reader identifies `.a52` and raw cartridge layouts and checks BIOS size. There is no guest build or console runtime. Connect the 6502C frontend to a 5200 map, ANTIC/GTIA, POKEY and analog controller inputs; treat the 40 KiB banked board separately.
- Why: The size-based layout and BIOS check cannot boot a cartridge or expose controller and interrupt timing.
- Where: `guests/a5200/formats/`, `runtime/guests/a8/` for related devices.
- Verify: Lift a synthetic boot fixture and fixed-layout cartridge, assert its frame and controller result, then test both bank windows of a 40 KiB fixture.

### Atari 7800 (`a7800`)

#### MARIA and first cartridge boot (large; hardware not needed for first fixture)

- Missing: `.a78` versions 1 to 4 and headerless mapper guesses are readable. There is no running guest, MARIA display-list DMA or 7800 bus and device integration. Header flags for sound chips, controllers and saves are not device implementations.
- Why: DMA steals CPU time, and cartridge mapping determines what both CPU and display fetches see.
- Where: `guests/a7800/formats/`, `runtime/guests/a2600/` for TIA/RIOT interfaces.
- Verify: Boot an authored linear cart, compare display bytes and DMA timing, then exercise one banked mapper and an optional audio chip independently.

### Atari 8-bit computers (`a8`)

#### Lift the OS and start a program (large; hardware comparison later)

- Missing: ATR, XFD, ATX, XEX, CAS and cartridge formats can be inspected. The machine and scheduler run hand-written lifted-style blocks, and the replacement OS and BASIC build. There is no guest crate discovering and lifting the OS and a program into a runnable build. Cartridge banking covers only a subset of recognized types; disk seek/rotation and cassette signal timing remain partial.
- Why: Device tests do not prove that a reset vector, banked OS calls and interrupts resolve through generated code.
- Where: `guests/a8/`, `runtime/guests/a8/`, `docs/coverage/a8/`.
- Verify: Run `make -C runtime test-a8`; then lift the replacement OS and an authored XEX, checking reset, a bank change, an IRQ and a displayed result. Keep disk and cassette timing as separate checks.

### Amiga and CD32 (`amiga`)

#### First lifted machine (large; hardware comparison later)

- Missing: ADF and extended ADF, disk/filesystem layouts, hunks and Kickstart identification are read-only tools today. There is no discovery, guest, runtime or import stage. Start with a 68000 hunk and one OCS configuration before ECS/AGA, 68EC020, CD32 and more complex disk/filesystem variants.
- Why: Hunk relocations alone do not define startup, custom-chip DMA or interrupt ordering.
- Where: `guests/amiga/formats/`, `guests/amiga/tools/`, `cpus/m68k/`.
- Verify: Lift an authored hunk with a relocation and a known memory result; then compare Copper, Blitter, Paula and CIA events for small separate fixtures before testing a boot sequence.

### Android (`android`)

#### APK staging, Android services and native libraries (large; hardware not needed for first fixture)

- Missing: APK metadata, resources, DEX and ABI-specific libraries can be inspected. A closed DEX program emits C and runs on the shared Java runtime outside `relift build`. There is no Android app stage with framework lifecycle, input, display, audio or JNI/native-library integration.
- Why: A correct DEX console program is not an Android activity, and finding an ABI library is not linking or running it.
- Where: `guests/android/formats/`, `guests/android/guest/`, `cpus/dalvik/`, `runtime/cpus/jvm/`.
- Verify: Preserve the JVM comparison fixtures. Import an authored APK and run a minimal activity lifecycle with a known result before adding a separately checked JNI call and rendered or audio output.

### Apple II, II+, IIe and IIc (`apple2`)

#### Disk II and lifted startup (large; hardware captures needed for analog/video edge cases)

- Missing: Disk and ROM readers, the machine and the video path exist and have synthetic tests; monochrome video also has an oracle comparison. There is no Disk II device or guest discovery/build path. WOZ FLUX/WRIT handling and some right-edge and composite color behavior remain unverified or unimplemented.
- Why: A bit-level image is not a timed drive, and a generated frame is not lifted firmware reaching that frame.
- Where: `guests/apple2/formats/`, `runtime/guests/apple2/`, `docs/coverage/apple2/notes.tsv`.
- Verify: Run `make -C runtime test-apple2`; lift an authored ROM that reads a synthetic disk track. Compare latch/track timing and verify disputed composite edges separately with captures.

### Atari ST / STE (`atarist`)

#### Lifted boot and unfinished device modes (large; hardware needed for disputed timing)

- Missing: ST/MSA/STX sector inputs, FAT12, GEMDOS and ROM headers can be read; discovery and machine devices including a Shifter are present. There is no guest build or lifted TOS boot. Mid-line border opening, STE DMA sound and Blitter effects, and ACSI go beyond the modeled subset.
- Why: Shifter fixtures exercise the device, not the OS boot path or the remaining bus arbitration.
- Where: `guests/atarist/analyze/`, `runtime/guests/atarist/`, `docs/coverage/atarist/notes.tsv`.
- Verify: Run `make -C runtime test-atarist`; lift an authored boot sector and confirm its display and floppy/IRQ ordering. Use hardware evidence for palette and YM2149 readback disagreements.

### BBC Micro (`bbc`)

#### Boot and filing-system devices (large; hardware comparison later)

- Missing: SSD/DSD, UEF and sideways ROM readers, a discovery adapter and machine/display/keyboard code exist. There is no runnable guest. ACIA/serial ULA, ADC and Tube are stubs or absent; readable UEF content is not a working cassette path.
- Why: Startup must bind lifted MOS and program code to paging, the slow bus and the actual device IRQ sources.
- Where: `guests/bbc/analyze/`, `guests/bbc/formats/`, `runtime/guests/bbc/`, `docs/coverage/bbc/notes.tsv`.
- Verify: Run `make -C runtime test-bbc`; lift an authored reset and sideways-ROM fixture with a known screen result, then test disc and cassette IRQ traces separately.

### Commodore 64 (`c64`)

#### Real drive, tape and cartridge behavior (large; hardware comparison later)

- Missing: The CLI runs PRG, P00, the first program in T64 or D64, and type 0 CRT with supplied ROMs; end-to-end tests use synthetic ROMs. D64/T64 program injection is not 1541 or datasette loading. The running guest lacks drive CPU integration, TAP loading, banked CRT and disk saves; G64 parsing does not make it runnable.
- Why: Loaders and writes observe the IEC or tape protocol and mapping, not just extracted file bytes.
- Where: `guests/c64/stage/`, `runtime/guests/c64/`, `relift/tests/e2e_c64.rs`.
- Verify: Add authored IEC read/write, tape pulse and CRT bank fixtures. Check bytes, signal transitions, save/reload, and a named stop on an unsupported mapping.

#### SID analog and readback accuracy (medium per group; needs hardware captures)

- Missing: The runnable guest produces SID audio, but combined waveforms, chip-dependent filter response and 8580 bus decay remain approximate or unchecked.
- Why: A non-silent mix does not distinguish revisions or validate register readback and analog levels.
- Where: `runtime/guests/c64/`, `docs/coverage/c64/notes.tsv`.
- Verify: Isolate each mode in an authored register script. Compare OSC3 bytes and calibrated audio across documented 6581 and 8580 revisions; report variation separately from model error.

### CD-i (`cdi`)

#### From disc and modules to CD-RTOS execution (large; hardware comparison later)

- Missing: Raw, stripped and cooked Green Book sectors and OS-9/68K modules can be inspected. The SCC68070 frontend exists, but there is no CD-i guest or runtime. Logical file interleave is not a real-time CDIC audio/video channel.
- Why: Module parsing supplies neither a CD-RTOS service contract nor MCD212, CDIC or input behavior.
- Where: `guests/cdi/formats/`, `cpus/m68k/`, `docs/coverage/cdi/notes.tsv`.
- Verify: Build a synthetic disc and module, lift its entry and verify one service result. Separately compare video and ADPCM timing and real-time sector/channel selection.

### Fairchild Channel F (`channelf`)

#### BIOS fidelity and timing (medium per group; needs hardware captures)

- Missing: The CLI imports, builds and runs cartridges using the bundled replacement BIOS or a supplied BIOS. The replacement lacks the built-in games; its glyph drawing and paths that read code as pixels can differ in timing. Tone decay and machine behavior lack hardware verification.
- Why: A passing synthetic cartridge does not establish BIOS entry timing or the analog tone envelope.
- Where: `guests/channelf/bios/`, `guests/channelf/stage/`, `runtime/guests/channelf/`, `relift/tests/e2e_channelf.rs`.
- Verify: Compare authored cartridge video and port traces for key BIOS calls, bank transitions and tone decay. Record the console revision and distinguish replacement BIOS behavior from machine timing.

### Amstrad CPC (`cpc`)

#### Wire shared formats to a CPC machine (large; hardware not needed for first fixture)

- Missing: The shared `zx` readers handle CDT tape, CPC snapshots and DSK/EDSK images; the Z80 frontend is available. There is no separate CPC CLI guest or running CPC machine. Add model-specific paging, CRTC and gate array, PPI/AY interaction and media timing without duplicating the readers.
- Why: A snapshot can restore bytes on paper but needs a device and interrupt clock to resume execution.
- Where: `guests/zx/formats/`, `cpus/z80/`, `docs/coverage/planned.tsv`.
- Verify: Lift and resume an authored snapshot, check a frame and an IRQ trace, then test tape and floppy separately. Keep CPC-specific checks with the shared Spectrum/CPC implementation.

### Dreamcast (`dreamcast`)

#### Connect SH-4 discovery to a first boot (large; hardware comparison later)

- Missing: GDI, CUE, CHD, ISO 9660, IP.BIN, homebrew ELF and boot ROM/flash readers exist. The SH-4 frontend, boot ROM discovery and pieces of the Holly/on-chip runtime exist, but there is no end-to-end boot. The path still needs guest emission and dispatch, GD-ROM integration, PowerVR drawing, AICA and Maple beyond the current device subset.
- Why: A discovered boot block and modeled registers do not establish that emitted code reaches a loaded program.
- Where: `guests/dreamcast/analyze/`, `guests/dreamcast/formats/`, `cpus/sh/`, `runtime/guests/dreamcast/`.
- Read first: [SH-4 frontend limits](cpus/sh/README.md) and [Dreamcast coverage notes](docs/coverage/dreamcast/notes.tsv).
- Verify: Test the SH-4 frontend and `make -C runtime test-dreamcast`; then execute a lifted synthetic boot ROM and authored ELF to a known serial or memory result. Keep FPU estimate and display timing measurements separate.

### Enterprise 64/128 (`enterprise`)

#### EXOS startup and machine timing (large; needs hardware for disputed timing)

- Missing: EXOS modules and EXDOS FAT12 images can be read; machine, Nick and Dave code is present. There is no runnable guest. Nick/Dave VINT edge placement, bus wait states, palette and analog sound behavior still have reference disagreements or no hardware measurement.
- Why: An oracle that omits wait states cannot prove CPU contention or interrupt timing.
- Where: `guests/enterprise/formats/`, `runtime/guests/enterprise/`, `docs/coverage/enterprise/notes.tsv`.
- Verify: Run `make -C runtime test-enterprise`; lift a small authored EXOS program and check output. Record VINT edges and contended memory accesses on hardware rather than treating an oracle match as timing evidence.

### ESP32 (`esp32`)

#### Xtensa LX6 and first firmware execution (large; hardware comparison later)

- Missing: App, bootloader, partition and whole-flash images can be inspected, including OTA selection metadata. ELF identification is header-only. There is no LX6 frontend, runtime or runnable guest; start with an authored standalone image and minimal memory map before ROM/ESP-IDF calls and peripherals.
- Why: Segment addresses and a selected boot slot do not establish instruction or peripheral behavior.
- Where: `guests/esp32/formats/`, `guests/esp32/tools/`, `docs/coverage/esp32/`.
- Verify: Test synthetic firmware layout and instruction known answers, then lift a fixture to a known memory or UART result with a named stop on an unmodeled peripheral.

### Flash (`flash`)

#### AVM2 player integration and distinct AVM1 path (large; no console hardware needed)

- Missing: SWF inspection walks timelines, actions and embedded ABC files; supported AVM2 methods emit C, with named stops for failures. The separate headless Ruffle trace harness is not execution of that C. The AVM2 object/runtime primitives and player integration are unfinished; AVM1 actions are collected, not lifted.
- Why: Bytecode, timeline scheduling and player services must agree before a lifted movie can run.
- Where: `guests/flash/formats/`, `guests/flash/guest/`, `cpus/avm2/`, `runtime/guests/flash/`.
- Verify: Execute emitted methods from an authored SWF and compare trace, object effects and frame order to the reference harness. Keep AVM1 and dynamically loaded code as separate tests and require a named stop where unsupported.

### FM Towns (`fmtowns`)

#### Disc import and startup (large; synthetic fixtures)

- Current: `relift-fmtowns` inspects disc images and executable headers. IPL addresses describe a record, not a boot result.
- Missing: Multi-session or scrambled CloneCD images. Each TOC track needs a TRACK section and a single A2 lead-out must exactly match the IMG length.
- Missing: CHD, MDS, non-binary CUE files and Mode 2 Form 2 user reads. Add synthetic sector and track-boundary checks in `core/cdimage` for each new input.
- Missing: FM Towns floppy import. Connect `core/diskimg` and test raw and D77/D88 geometry.
- Missing: COM identification beyond the filename and size, executable loading, relocation and unpacking. Check an authored executable against a known memory layout.
- Missing: The Towns i386 startup contract, BIOS, devices and runtime. An I/O port inventory needs an independent source review. Shared instruction translation does not provide a machine model.
- Where: `guests/fmtowns/formats/`, `cpus/x86/`, `core/stage/`.
- Verify: Run the formats and CLI suites separately from future lifted startup tests. For startup, require a known output and a named stop on an unimplemented device.

### Genesis / Mega Drive (`genesis`)

#### Serial, external interrupt and accessory timing (medium per group; needs console captures)

- Current: The rear EXT connector follows the [documented board populations](https://consolemods.org/wiki/Genesis:Motherboard_Differences), including fitted Japanese VA7 and unpopulated Taiwanese VA7. Launch tests compare an attached and unplugged pad on each profile and verify that the internal EXT UART registers remain readable and writable when the connector is absent.
- Missing: The registered stage imports, builds and runs supported Genesis cartridges; synthetic runs cover uploaded Z80 code, video, audio and save I/O. UART and external IRQ paths exist, but status-read arming, overrun, framing error, acknowledge ordering and physical latency are not verified. Accessory packet checks do not prove live input or settling times.
- Current: Genesis and Sega CD accessory traffic crosses the [numbered front and rear DE-9 sockets and the passive Saturn pin map](https://plutiedev.com/io-pinout). The pin-level tests verify signal direction, the fixed supply and ground, and the stock TH/TR resistor placements. They do not measure clone wiring, settling time, analog contention, or the voltage drop across those resistors.
- Why: A scripted packet or IRQ does not cover what real controller ports latch as signals change.
- Where: `guests/genesis/stage/`, `runtime/guests/genesis/mdio.c`, `runtime/guests/genesis/mdserial.c`, `relift/tests/e2e_genesis.rs`.
- Read first: [serial and external IRQ probe](docs/coverage/genesis/probes/serial-irq.md).
- Verify: Capture timing and status across the probe phases on a documented board revision; add replay cases from the measurements and keep accessory host-input checks separate.

#### Rows that need a console (57 rows; medium per group)

These rows need an observation not specified by the cited source. The maintainer has no Genesis or Mega Drive. The source-backed code or launch gaps are separate; missing software is not, by itself, a reason to require a console. For aggregate rows, the dependencies below must be settled too.

| Table | Row | Unresolved observation or what to measure |
|---|---|---|
| `modes` | `kabuto-hardware-notes.precise-details-of-sprite-rendering.sprites-beyond-80` | [Source](https://www.plutiedev.com/mirror/kabuto-hardware-notes). Link sprite 0 to each absent entry and capture tagged sprite pixels and collision/overflow at a fixed line; distinguish alias from unstable Y/link latch. |
| `modes` | `kabuto-hardware-notes.timing-tricks-with-the-h40-mode-flags` | [Source](https://www.plutiedev.com/mirror/kabuto-hardware-notes). Phase-sweep mid-line R12 clock change; capture H counter, VRAM effects and clock edge. Static widths are already modeled. |
| `modes` | `kabuto-hardware-notes.mode-4` | [Source](https://www.plutiedev.com/mirror/kabuto-hardware-notes). Measure FIFO first drain/free slots and RGB with tagged sources through columns 32–39, including idle DRAM fetch. Published full slot list is speculative. |
| `modes` | `kabuto-hardware-notes.mode-4.bus-activity` | [Source](https://www.plutiedev.com/mirror/kabuto-hardware-notes). In Mode 4, phase-sweep the first accepted data-port write and FIFO drain for each active/blank slot in H32 and forced H40, with a saturated FIFO and a single-entry control. Tag idle DRAM fetches separately. |
| `modes` | `kabuto-hardware-notes.mode-4.broken-h40-mode` | [Source](https://www.plutiedev.com/mirror/kabuto-hardware-notes). In forced H40 Mode 4, capture RGB and the H counter through columns 32–39 with separately tagged plane, sprite and idle data. Compare writes/reads at those same slot indices to a standard H32 run. |
| `modes` | `kabuto-hardware-notes.the-mighty-debug-register` | [Source](https://www.plutiedev.com/mirror/kabuto-hardware-notes). Isolate each remaining one-hot bit effect at known bus phase; do not write hazardous pin directions on stock hardware. |
| `modes` | `kabuto-hardware-notes.the-mighty-debug-register.debug-register-bits` | [Source](https://www.plutiedev.com/mirror/kabuto-hardware-notes). Isolate each remaining one-hot bit effect at known bus phase; do not write hazardous pin directions on stock hardware. |
| `modes` | `kabuto-hardware-notes.debug-display-mode-combinations-of-bits-8-7-6.vertical-border-for-plane-a-b-also-for-disabled-display` | [Source](https://www.plutiedev.com/mirror/kabuto-hardware-notes). Initial refresh phase plus complete A/B forced idle DRAM RGB stream in vertical blank and disabled active lines. Raster 511 alone is insufficient. |
| `modes` | `kabuto-hardware-notes.debug-register-write-glitches` | [Source](https://www.plutiedev.com/mirror/kabuto-hardware-notes). One common debug-write strobe as reference; simultaneously record persisted VRAM bytes, sprite displacement, first prefetch word and RGB aberration. |
| `modes` | `kabuto-hardware-notes.debug-register-write-glitches.vram-messup` | [Source](https://www.plutiedev.com/mirror/kabuto-hardware-notes). Sweep the debug-write strobe across a known VRAM operation. Read back the affected address and neighbors; record the first corrupted byte, its value, and whether the corruption survives another scanline. |
| `modes` | `kabuto-hardware-notes.debug-register-write-glitches.sprite-messup` | [Source](https://www.plutiedev.com/mirror/kabuto-hardware-notes). Sweep the debug-write strobe across sprite evaluation and fetch. Record the first displaced or dropped sprite, its scanline/X, and its collision and overflow flags against a no-write control. |
| `modes` | `kabuto-hardware-notes.debug-register-write-glitches.read-messup` | [Source](https://www.plutiedev.com/mirror/kabuto-hardware-notes). Fill VRAM with distinct adjacent words. At each debug-write phase, record the first VDP data-port prefetch word, the next word, and whether the memory read back later is unchanged. |
| `modes` | `kabuto-hardware-notes.debug-register-write-glitches.pixel-glitches` | [Source](https://www.plutiedev.com/mirror/kabuto-hardware-notes). Record the first and last wrong RGB pixels and their values around the debug-write strobe at fixed background and layer data; compare against a no-write field and retrace both display and blank intervals. |
| `modes` | `kabuto-hardware-notes.plane-masking-instability` | [Source](https://www.plutiedev.com/mirror/kabuto-hardware-notes). Repeated fixed opposing plane masks; capture output-index variation and independently read all 64 CRAM words for modifications. |
| `modes` | `kabuto-hardware-notes.plane-masking-instability.observations` | [Source](https://www.plutiedev.com/mirror/kabuto-hardware-notes). Hold the same conflicting plane patterns across repeated lines. Record each resulting output index and where it first changes; read all 64 CRAM words independently to distinguish unstable selection from a persistent palette write. |
| `modes` | `kabuto-hardware-notes.plane-masking-instability.background` | [Source](https://www.plutiedev.com/mirror/kabuto-hardware-notes). Vary only the background color index while holding the conflicting layer indices fixed. Record how the resulting RGB/index and persisted CRAM change as the background drives a disagreeing bit. |
| `modes` | `vdp-debug.general-remarks` | [Source](https://www.plutiedev.com/vdp-debug). Sweep selectors 0–15 with neighboring control and VRAM operations at a fixed bus phase. Read driven values and residue separately. For writable selectors observe which changes are live and which writes corrupt VRAM/CRAM. |
| `modes` | `vdp-debug.debug-register-1` | [Source](https://www.plutiedev.com/vdp-debug). Observe pin direction and timing only in an isolated high-impedance fixture; never deliberately connect two output drivers. ZCLK already tested. |
| `modes` | `vdp-debug.debug-register-1.bit-1-edclk-pin-function` | [Source](https://www.plutiedev.com/vdp-debug). Compare reset/clear/set pin direction, first transition and EDCLK frequency in H32 and H40; observe only in an isolated high-impedance fixture and never tie two outputs together. |
| `modes` | `io-ports.external-interrupt` | [Source](https://plutiedev.com/io-ports#external-interrupt). Falling TH as input and all three enable gates are already verified in a running 68000. Repeat phase 9 of [the probe](docs/coverage/genesis/probes/serial-irq.md), sweeping the second falling edge around interrupt acknowledge; record lost or duplicate level-two delivery and request-latch clearing after acknowledge. |
| `modes` | `io-ports.serial-mode` | [Source](https://www.plutiedev.com/io-ports). Measure first vs subsequent TX/RX at each baud and port. Observe unread, already-read and overrun transitions, edge/clear order and ISR status byte; per-direction specifics below. |
| `modes` | `io-ports.serial-mode.sending-bytes-in-serial-mode` | [Source](https://www.plutiedev.com/io-ports). Send 0x96 then 0x61 with and without a serial-control read at several phases before and after TX-ready. Capture full wire bytes/status and how long a status read remains effective. |
| `modes` | `io-ports.serial-mode.receiving-bytes-in-serial-mode` | [Source](https://www.plutiedev.com/io-ports). Inject alternating 0x96 and 0x61 with good/bad start/stop bits and unread overrun. Vary serial-control-before-RxData ordering and delay; record stale/new bytes, error/ready clears and interrupt state. |
| `modes` | `controllers.troubleshooting` | [Source](https://www.plutiedev.com/controllers). Use the same held buttons and polling cadence on known-good and faulty pads. Record active-low nibbles, the stuck/cross-wired signal, port/pad isolation and reset; use the normal mapping checks as controls. |
| `modes` | `controllers.troubleshooting.6-button-controllers-act-weird` | [Source](https://www.plutiedev.com/controllers). Sweep TH-write to nibble-read delay at all seven scan phases on official 3/6-button and representative clone pads. Compare a second scan in the same frame versus next frame and record timeout recovery. |
| `modes` | `printer` | [Source](https://www.plutiedev.com/printer). Use one authenticated adapter with each named printer, log P2 D0–D3 and Centronics data, /STROBE, /ACK and BUSY over detect, normal raster, busy writes and an unaccepted command; this is the parent row. |
| `modes` | `printer.compatible-printers` | [Source](https://www.plutiedev.com/printer). Compare bundled thermal and compatible ESC/P Centronics printers using the same command bytes and edge offsets; record adapter-ready/BUSY response, rejected-byte behavior and exact page output. |
| `modes` | `peripheral-id` | [Source](https://www.plutiedev.com/peripheral-id). See the child row: fixture must distinguish genuine packet/return behavior from a fixed ID, including accessories that have no standard ID. |
| `modes` | `peripheral-id.known-peripheral-ids` | [Source](https://www.plutiedev.com/peripheral-id). Capture Miracle Piano Genesis port connector/addressing, TX and RX framing/baud, guest activation bytes and returned data for known key/MIDI and non-key cases. Also capture six-button reset at each TH phase and log resulting ID ($C/$D) with controlled X/Y/Z/Mode states. |
| `modes` | `hardware-issues.cpu-and-memory-issues` | [Source](https://plutiedev.com/hardware-issues#cpu-and-memory-issues). Parent section inherits phase-dependent Z80 arbitration and clone IYH result. |
| `modes` | `hardware-issues.cpu-and-memory-issues.z80-accessing-68000-bus-when-68000-accesses-i-o-ports` | [Source](https://plutiedev.com/hardware-issues#z80-accessing-68000-bus-when-68000-accesses-i-o-ports). Published shortened-cycle warning supplies no phase window or sampled value. Measure same-cycle 68000 I/O versus plain WRAM control and Z80 returned byte. |
| `modes` | `hardware-issues.cpu-and-memory-issues.z80-s-ld-iyh-nn-instruction` | [Source](https://plutiedev.com/hardware-issues#z80-s-ld-iyh-nn-instruction). On the named Flashback clone and an original Z80, record IY and the completion-marker or next executed PC after `FD 26 40`, with IY initialized to a value that distinguishes a skipped operation and either-byte corruption. |
| `modes` | `hardware-issues.audio-issues.ssg-eg-support-in-clones` | [Source](https://plutiedev.com/hardware-issues#ssg-eg-support-in-clones). Use one audible carrier/operator. Compare the amplitude and phase at each SSG-EG repeat, invert and hold boundary on each named clone against an original YM2612/YM3438 trace. |
| `modes` | `hardware-issues.peripherals-etc` | [Source](https://plutiedev.com/hardware-issues#peripherals-etc). Aggregate: the wired pad and documented modem populations are covered. Still requires the TH settling curve, pull-up transition, wireless MODE+X+C startup and Nomad Sports Pad observations listed below. |
| `modes` | `hardware-issues.peripherals-etc.delay-when-toggling-the-th-line-when-reading-a-controller` | [Source](https://plutiedev.com/hardware-issues#delay-when-toggling-the-th-line-when-reading-a-controller). Sweep master-clock intervals from a TH output edge to the first stable changed nibble on each documented pad and board; record the last old and first new value. The published 2 µs software wait is not a measurement. |
| `modes` | `hardware-issues.peripherals-etc.backwards-compatibility-with-6-button-controllers` | [Source](https://plutiedev.com/hardware-issues#backwards-compatibility-with-6-button-controllers). Wired mode proved. Source names the wireless MODE+X+C workaround without receiver handshake, retention or capture. |
| `modes` | `hardware-issues.peripherals-etc.slow-i-o-pin-pull-up-when-toggling-pin-direction` | [Source](https://plutiedev.com/hardware-issues#slow-i-o-pin-pull-up-when-toggling-pin-direction). Drive a line low, change it to input, and record its threshold crossing and first guest-high sample with and without a pad on original hardware and Nomad. The [MK-1650 hardware test](https://github.com/ekeeke/Genesis-Plus-GX/issues/63#issuecomment-172347221) released TH and saw the old pad reply on TL/TR for a few cycles; reproduce that reply separately from directly releasing TL. |
| `modes` | `hardware-issues.peripherals-etc.sports-pad-on-a-nomad` | [Source](https://plutiedev.com/hardware-issues#sports-pad-on-a-nomad). Run the same Sports Pad and scripted X/Y displacement on Nomad and a normal console. Record TH/TL/TR, all four data nibbles, first missing/incorrect reply and the corresponding supply level/ripple. |
| `modes` | `hardware-issues.emulation-issues` | [Source](https://plutiedev.com/hardware-issues#emulation-issues). Aggregate inherits the guest-visible hard timing cases below. |
| `modes` | `hardware-issues.emulation-issues.hardware-delays-are-usually-not-emulated` | [Source](https://plutiedev.com/hardware-issues#hardware-delays-are-usually-not-emulated). 192 cycle advice not enough to model short-reset and YM writes around BUSY; measure DAC and timer side effects. |
| `modes` | `cartridge-slot.cartridge-pins` | [Source](https://plutiedev.com/cartridge-slot#cartridge-pins). Aggregate needs unknown SMS VA22 semantics and output/return behavior across mode changes. |
| `modes` | `cartridge-slot.cartridge-pins.signals-in-mega-drive-mode` | [Source](https://plutiedev.com/cartridge-slot#signals-in-mega-drive-mode). Named controls are sourced; cartridge-side DRAM row/column timing, segmented strobes and bus acknowledgment remain guest-visible and unsourced. |
| `modes` | `cartridge-slot.cartridge-pins.signals-in-master-system-mode` | [Source](https://plutiedev.com/cartridge-slot#signals-in-master-system-mode). Source labels VA22 explicitly unknown (Power Base Converter drives it low); pin cycle and real consuming device also missing. |
| `modes` | `cartridge-slot.video-signals` | [Source](https://plutiedev.com/cartridge-slot#video-signals). Source specifies which pins and EDCLK relation but not /YS for Mode 4 zero/blank boundaries or exact sync phases. No launch-facing compositor. |
| `modes` | `cartridge-slot.reset-signals` | [Source](https://plutiedev.com/cartridge-slot#reset-signals). Assert `/MRES` after writing distinct sentinels to 68000 RAM, Z80 RAM and cartridge state; compare retained values and CPU/VDP/YM/PSG restart against `/VRES` alone. Record the assertion/release order at the expansion and cartridge. |
| `modes` | `saving-sram.precautions` | [Source](https://plutiedev.com/saving-sram#precautions). In a controlled power-loss test with expendable storage, record which bytes change versus address, supply ramp, and backup-battery voltage; compare first/last bytes and untouched-data controls. The lifted checksum and interrupted-write recovery are already proven. |
| `registers` | `0xa1000e` | [Source](https://plutiedev.com/io-ports#serial-mode). Front port 1: Write two different TX bytes with and without the status read; sweep the second write through TX-busy and sample the stop bit to distinguish queued, dropped, or overwritten data. Start with the [4800-baud phase probe](docs/coverage/genesis/probes/serial-irq.md). |
| `registers` | `0xa10010` | [Source](https://plutiedev.com/io-ports#serial-mode). Front port 1: Inject valid, overrun, and bad-stop RX frames; read data both before and after status. Record which byte survives and the read that clears READY/error. Start with the [4800-baud phase probe](docs/coverage/genesis/probes/serial-irq.md). |
| `registers` | `0xa10012` | [Source](https://plutiedev.com/io-ports#serial-mode). Front port 1: Sweep a status read relative to TX write, last RX bit, and IRQ acknowledge. Record exact TX-ready, RX-ready and error flags, which access clears each, and how long the status-read arm lasts. Start with the [4800-baud phase probe](docs/coverage/genesis/probes/serial-irq.md). |
| `registers` | `0xa10014` | [Source](https://plutiedev.com/io-ports#serial-mode). Front port 2: Write two different TX bytes with and without the status read; sweep the second write through TX-busy and sample the stop bit to distinguish queued, dropped, or overwritten data. Start with the [4800-baud phase probe](docs/coverage/genesis/probes/serial-irq.md). |
| `registers` | `0xa10016` | [Source](https://plutiedev.com/io-ports#serial-mode). Front port 2: Inject valid, overrun, and bad-stop RX frames; read data both before and after status. Record which byte survives and the read that clears READY/error. Start with the [4800-baud phase probe](docs/coverage/genesis/probes/serial-irq.md). |
| `registers` | `0xa10018` | [Source](https://plutiedev.com/io-ports#serial-mode). Front port 2: Sweep a status read relative to TX write, last RX bit, and IRQ acknowledge. Record exact TX-ready, RX-ready and error flags, which access clears each, and how long the status-read arm lasts. Start with the [4800-baud phase probe](docs/coverage/genesis/probes/serial-irq.md). |
| `registers` | `0xa1001a` | [Source](https://plutiedev.com/io-ports#serial-mode). Rear EXT: Write two different TX bytes with and without the status read; sweep the second write through TX-busy and sample the stop bit to distinguish queued, dropped, or overwritten data. Start with the [4800-baud phase probe](docs/coverage/genesis/probes/serial-irq.md). |
| `registers` | `0xa1001c` | [Source](https://plutiedev.com/io-ports#serial-mode). Rear EXT: Inject valid, overrun, and bad-stop RX frames; read data both before and after status. Record which byte survives and the read that clears READY/error. Start with the [4800-baud phase probe](docs/coverage/genesis/probes/serial-irq.md). |
| `registers` | `0xa1001e` | [Source](https://plutiedev.com/io-ports#serial-mode). Rear EXT: Sweep a status read relative to TX write, last RX bit, and IRQ acknowledge. Record exact TX-ready, RX-ready and error flags, which access clears each, and how long the status-read arm lasts. Start with the [4800-baud phase probe](docs/coverage/genesis/probes/serial-irq.md). |
| `registers` | `0xa11000` | [Source](https://segaretro.org/Sega_Mega_Drive/Memory_map). Read both lanes immediately after reset and after one-hot writes to each lane; distinguish driven values from open bus, and observe DRAM refresh and CPU-bus strobes. The published map only names the register; the [FC1004 die-derived arbiter](https://github.com/nukeykt/Nuked-MD/blob/594ca2a494104df559a907db7c8f5602a93b2078/arbiter.c#L254-L288) predicts a D8 write latch affecting cartridge `/CE0`. Compare `/CE0` with that prediction and repeat on a discrete-arbiter board. |
| `sound` | `ym:0:0x27` | [Source](https://plutiedev.com/ym2612-registers). Sweep a Timer A LOAD edge against the YM clock on both YM2612 and YM3438. Measure first overflow and CSM key timing; change total level immediately before/after overflow and record which value is used on the first affected operator sample. [YM2612 bench tests](https://gendev.spritesmind.net/forum/viewtopic.php?p=5650#p5650) report no initial CSM key-on, whereas the [die-derived model](https://github.com/nukeykt/Nuked-MD/blob/594ca2a494104df559a907db7c8f5602a93b2078/fm.c#L2200-L2225) predicts one under sampled LOAD. |

Use a source-authored guest program and change one input at a time. Record console revision, accessory model, clock mode, the matching control trace, and guest-visible results. Debug bits that can make pins drive against each other are only for an isolated, high-impedance fixture.

#### Saturn keyboard timing beyond the documented packet contract

- The Saturn keyboard's 12-nibble packet and TR/TL handshake are covered. Plutiedev prescribes waiting for TL, but gives no exact pin-settling or typematic values. Beetle Saturn's PS/2 profile uses 400 ms then 1/30 s, and its native Japanese profile counts 30 reports then six; those are emulator reference values, not console measurements. Measure TR→TL and the first stable data nibble, and repeat after a held key across successive read rates on both physical variants. This is additional hardware fidelity, not a missing behavior in the documented packet rows.

#### Documented cartridge signals without a supported consumer

- `cartridge-slot.advanced-address-decoding`: [Plutiedev](https://www.plutiedev.com/cartridge-slot#advanced-address-decoding) specifies full address, byte lanes, `/CAS0`, and the three non-acknowledging windows. The generic callback is tested, but no authorized, documented board exercising `$800000–$9FFFFF`, `$A15000–$A15FFF`, or `$B00000–$BFFFFF` as a cartridge-selected, acknowledged read/write in a launched program has been found. A board witness must also distinguish an address or byte lane that it does not acknowledge. The documented 32X and SVP cases are separate systems.
- `cartridge-slot.audio-input`: [Plutiedev](https://www.plutiedev.com/cartridge-slot#audio-input) specifies the independent cartridge left/right inputs. The Power Base Mini FM is a documented mono source, not proof of separate SL1/SR1 traffic, and the documented stereo 32X case is a separate system. Need a supported, documented stereo source with distinguishable input on both pins; exact analog gain is a separate question.

### Intellivision (`intv`)

#### STIC and runnable console stage (large; hardware comparison later)

- Missing: BIN+CFG, Intellicart and supported LUIGI files are mapped; CP1610 discovery emits lifted units. A bus, PSG and controller runtime exists, but STIC is an unfilled device interface and there is no CLI run stage. Copies of code into RAM are not a supported execution path.
- Why: Video bus requests affect CPU execution, and lifted units alone do not connect reset, firmware and machine events.
- Where: `guests/intv/guest/`, `guests/intv/analyze/`, `runtime/guests/intv/intv.h`.
- Verify: Run `make -C runtime test-intv`; lift authored EXEC and cartridge fixtures and verify bank dispatch, a STIC bus request and a frame. Preserve a named stop for undiscovered RAM code.

### iOS and iPadOS (`ios`)

#### Run a lifted app (large; device comparison after first fixture)

- Missing: IPA, `.app` and supported bare Mach-O inputs can feed import and build through the macOS stage and an app's dependency closure. There is synthetic evidence for that path. `relift run` refuses iOS apps; process startup, framework lifecycle, display, audio and input remain missing.
- Why: Resolving the app, cache and embedded images does not establish execution in an iOS process environment.
- Where: `guests/ios/formats/`, `guests/ios/guest/`, `guests/ios/stage/`, `relift/tests/ios_import.rs`.
- Verify: Retain import/build and platform rejection tests. Start a lifted synthetic app with a known entry and exit result, then verify one framework lifecycle callback before adding user-facing services.

### Atari Jaguar (`jaguar`)

#### First 68000 guest, then Tom and Jerry (large; hardware comparison later)

- Missing: The tools inspect cartridge images, ABS/COFF executables and blobs with a load address. The M68000 frontend exists; the Tom GPU and Jerry DSP instruction paths, runtime and console build stage do not.
- Why: Format entry addresses do not cover bus ownership, shared memory or GPU/DSP work started by the 68000.
- Where: `guests/jaguar/formats/`, `cpus/m68k/`, `docs/coverage/jaguar/`.
- Verify: Lift an authored 68000 fixture to a known memory result, then independently verify Tom/Jerry known-answer cases, shared-memory notifications and a rendered frame.

### Java ME (`java`)

#### MIDP UI, input and lifecycle beyond startup (large; no device needed for first fixture)

- Missing: JAR/JAD suites with supported class files can import, build and run headlessly; the first MIDlet is constructed and starts. The small bootstrap class library is not full CLDC/MIDP. LCDUI/Canvas, key events, persistence, audio and lifecycle transitions beyond the current headless subset need separate coverage.
- Why: Printing a result from `startApp` does not exercise the event loop, repaint order or persistence.
- Where: `guests/java/guest/`, `guests/java/stage/`, `runtime/cpus/jvm/`, `relift/tests/e2e_java.rs`.
- Verify: Run an authored MIDlet that starts, paints and handles a scripted key; check lifecycle ordering and frame output, then add a record-store restart test and separate audio checks.

### Atari Lynx (`lynx`)

#### First runnable BLL program (large; hardware comparison later)

- Missing: `.lnx`, headerless `.lyx` and BLL files can be inspected. There is no console runtime or runnable guest. Start with an authored BLL program and the 65SC02 frontend, then model Suzy, Mikey, input, timers and cartridge access.
- Why: A BLL load address or cartridge bank size does not provide the machine state or sprite and audio timing.
- Where: `guests/lynx/formats/`, `guests/lynx/tools/`, `docs/coverage/lynx/`.
- Verify: Lift a small authored BLL fixture to a known memory result, then compare sprite output, timer IRQ order and Mikey audio independently.

### Classic Macintosh (68k) (`mac68k`)

#### Load and run one segmented application (large; hardware comparison later)

- Missing: Disk images, MFS/HFS, resource forks and `CODE` segments are read; compressed resource data is not expanded. Nothing is lifted or run. Define a first 68000 Segment Loader and Toolbox contract before adding later 68k profiles and full machine devices.
- Why: Reading segment tables does not resolve intersegment calls, A-line traps, QuickDraw or event delivery.
- Where: `guests/mac68k/formats/`, `guests/mac68k/tools/`, `cpus/m68k/`.
- Verify: Load an authored application with two `CODE` segments, lift a call across them and check a named trap result. Test framebuffer and input as separate milestones.

### PowerPC Macintosh (`macppc`)

#### PEF load and first lifted PowerPC program (large; hardware needed for disputed CPU results)

- Missing: PEF, `cfrg`, ROM metadata and HFS+/HFSX readers exist, including PEF fixups. No runnable Macintosh guest connects them to imports, startup and hardware. HFS+ journal recognition is not replay. The G3/G4 frontends exist; mixed-mode 68k and additional PowerPC profiles are separate gaps.
- Why: Parsed fixups do not establish import calling conventions, a usable OS environment or the mixed-mode transition.
- Where: `guests/macppc/formats/`, `cpus/ppc/`, `docs/coverage/macppc/notes.tsv`.
- Verify: Lift an authored PEF executable and library and check a resolved import, relocation and result. Keep Mixed Mode and G4 estimate/non-IEEE behavior as distinct tests with hardware evidence where needed.

### Neo Geo (`neogeo`)

#### First cartridge machine, then CD boot (large; hardware comparison later)

- Missing: Cartridge sets and Neo Geo CD disc metadata (CUE, ISO 9660 and IPL.TXT) can be read, and the YM2610 runs as a C device. There is no runnable guest or LSPC video; the 68000 and Z80 paths are not integrated into a Neo Geo machine.
- Why: Disc metadata and a standalone audio core do not establish BIOS startup, sprite rendering or main/sound CPU communication.
- Where: `guests/neogeo/formats/`, `runtime/guests/neogeo/`, `docs/coverage/neogeo/`.
- Verify: Lift an authored cartridge and sound program, checking command exchange, frame and audio output; prove CD loading and IPL ordering with a separate synthetic disc.

### NES and Famicom (`nes`)

#### Wire cartridge import and lifted execution (large; hardware comparison later)

- Missing: iNES, NES 2.0, UNIF, FDS and QD are read; the 2A03 frontend and runtime bus, PPU, APU, controller and several mapper implementations are present. There is no guest build stage tying discovery and emitted code to the machine. Reading FDS/QD files is not Famicom Disk System execution.
- Why: Board-specific bank changes, DMA and PPU/APU interrupts must reach the right lifted code at the right cycle.
- Where: `guests/nes/formats/`, `runtime/guests/nes/`, `docs/coverage/nes/`.
- Verify: Run `make -C runtime test-nes`; then import and lift an authored NROM, verify frames and CPU/PPU IRQ timing against a reference, and repeat with a bank-switching fixture. Treat Disk System boot as a separate milestone.

### Odyssey 2 and Videopac (`odyssey2`)

#### Execution from RAM (medium; synthetic only)

- Missing: The cartridge, user-supplied 8048 BIOS and 8244 character ROM already build and run through the CLI. The lifter covers cartridge banks and BIOS, but a jump into code copied to RAM stops as a discovery miss.
- Why: A program that copies a routine into RAM cannot call it, even when the copied bytes can be established ahead of time.
- Where: `guests/odyssey2/analyze/`, `guests/odyssey2/guest/`, `runtime/guests/odyssey2/run/`.
- Verify: Extend `relift/tests/e2e_odyssey2.rs` with a known copy followed by a call and a separate unknown target that still produces a stop report.

#### Videopac+ and voice (large; needs hardware captures)

- Missing: The 8243 and EF9340/EF9341 for Videopac+ and the voice module are not modeled.
- Why: The base 8244 display and sound do not supply the extra video, I/O or speech behavior.
- Where: `runtime/guests/odyssey2/ports.c`, `runtime/guests/odyssey2/vdc.c`, `docs/coverage/odyssey2/`.
- Verify: Use separate register, display and speech fixtures; compare with hardware recordings before claiming parity.

### PlayStation 4 (`orbis`)

- Vulkan pipeline persistence can shorten compilation on later starts, not frame time once compiled. Drivers may return only a header or omit pipelines; RTX 3090 savings are unmeasured. Each file holds at most 256 MiB of driver data; concurrent saves replace rather than merge, and forced termination may lose pending updates.

#### GNM and controller bring-up (large; synthetic baseline, hardware parity unverified)

- Missing: The CLI runs a synthetic Sony x86-64 executable using the Jaguar profile. Clear Sony ELF, clear SELF and extracted folders containing `eboot.bin` are accepted. The shared runtime has basic legacy 48 kHz PCM, but this does not establish PS4 GNM rendering or the DualShock 4 ABI.
- Why: A headless exit through a kernel import does not exercise the GFX7 packet, shader or controller paths; PS5-specific tests do not establish PS4 support.
- Where: `guests/orbis/stage/`, `runtime/guests/orbis/pm4_gfx7.c`, `runtime/guests/orbis/pad.c`.
- Read first: `docs/coverage/orbis/areas.tsv` and `docs/coverage/orbis/gpu-isa.tsv`.
- `gfx7::compute_wave` is staged for one direct group of 1–64 threads in X, Y=Z=1, seven user words, MODE 0xc0, disabled traps and a 1024-byte window. The shader must end in an indexed four-dword store, wait and ENDPGM within 64 words. CI passes the inactive tail length in ABI word 32. Extra windows, larger groups, trap enables and nonmatching shader bytes stop.
- CI M0-relative compute moves require a proven SGPR/VGPR allocation and checked fault publication. The immutable-code catalog does not prove that allocation; it still refuses these moves. The explicit-allocation KAT is not PS4 hardware evidence.
- `vopc:0x90`–`0x97`, `0xb0`–`0xb7`, `0xd0`–`0xd7`, `0xf0`–`0xf7`: the Jaguar integer CMPX fixture checks both result words, EXEC, inactive stores and unchanged tail records in 64 dispatches. Sea Islands §10.3.1 defines a single DWORD for LDS_DIRECT. For `0xb0`–`0xb7` and `0xf0`–`0xf7`, confirm on console whether the wide form accepts this selector and what the upper bits are. No graphics wave placement or multi-wave launch proof.
- `sopk:0x0e` CMPK_LE_U32 and `sopk:0x10` MULK_I32 use Sea Islands ch. 5 provisionally: CMPK changes only SCC and MULK changes only the low destination word, preserving SCC. LLVM `87f0227cb60147a26a1eeb4fb06e3b505e9c7261` `SOPInstructions.td:1043–1060,1098–1105,2544–2546` agrees for GFX6/7. Chapters 12 and 13 instead give CMPK a destination write and MULK an overflow SCC. On PS4 record both destination and SCC before and after smaller, equal and larger compares and overflowing and non-overflowing products, presetting SCC both ways.
- For `smrd:0x00`, `smrd:0x01`, `smrd:0x02`, `smrd:0x03`, `smrd:0x04`, Sea Islands Table 7.1 specifies byte offsets from SGPRs and dword immediates; chapter 13 SMRD describes the SGPR offset as dwords. The translated Radeon 890M readback for base `0x10400` gave the same first word at `0x10408` for immediate 2, SGPR value 11 and literal 9 after rounding down. All words of each width matched. This verifies the Table 7.1 implementation, not native PS4 behavior.
- For each of `mubuf:0x30`, `mubuf:0x31`, `mubuf:0x32`, `mubuf:0x33`, `mubuf:0x35`, `mubuf:0x36`, `mubuf:0x37`, `mubuf:0x38`, `mubuf:0x39`, `mubuf:0x3a`, `mubuf:0x3b`, `mubuf:0x3c`, `mubuf:0x3d`, `mubuf:0x50`, `mubuf:0x51`, `mubuf:0x52`, `mubuf:0x53`, `mubuf:0x55`, `mubuf:0x56`, `mubuf:0x57`, `mubuf:0x58`, `mubuf:0x59`, `mubuf:0x5a`, `mubuf:0x5b`, `mubuf:0x5c`, `mubuf:0x5d`, test TFE on a PRT failure and SLC with an independent observer. The resident, single-wave dispatch cannot establish either. For ADDR64, compare two valid addresses: Table 8.2 adds the resource base to VADDR and chapter 13 says to ignore the base. The translated path uses Table 8.2. A native measurement is still needed.
- PS4 compute, 2026-12-28, `zero-groups` source `2e2b5269284ef674b33bb3d8d8af6dc178689736`, results SHA-256 `1a2831f86d9f0481dcc4f7c619ce3c7c6a7320504f309bfc32303536b2e0491c`. RSRC1 `0x40` selects FLOAT_MODE 0: round to nearest even, flush FP32 input and output denormals, IEEE and DX10 clamp disabled. All twelve negative-zero cases retained `80000000` only without scale or clamp. OMOD ×2, ×4 and ×0.5 and every CLAMP combination returned `00000000`. `ps4_gnm_console_zero` checks all 96 words through the translated graphics path. This settles the last open modifier question for `vop3:0x1a1`, `vop3:0x1a2`, `vop3:0x1a3`, `vop3:0x1a4`.
- For `vop3:0x103`, `vop3:0x104`, `vop3:0x105`, `vop3:0x108`, `vop3:0x10d`, `vop3:0x10e`, `vop3:0x10f`, `vop3:0x110`: PS4 `scale`, 2026-12-28, source `fab9a7347b5c30155ac9fee51bc5981455a2be7b`, results SHA-256 `8ebb64a98f125915faf3fe4de4fe0aeeefd9c464144f5fe30346d6dbcc1e7387`. RSRC1 `0x40`, FLOAT_MODE 0. Both minimum normal baselines survived. Halving `80800000` produced `80000000`; halving `00800000` produced `00000000`. This is a scale-induced flush, distinct from scaling an existing zero. All 128 words matched, resolving the remaining eight modifier questions.
- The same PS4 `vectors` capture covered `vop3:0x144`–`vop3:0x147` on six signed axes and two ties. All 32 matched Sea Islands ch. 12 after correcting the checker to negate floating-point +0 for CUBESC. Z wins three-way ties, then Y over X. The PS4 `lighting` capture (2026-12-28, source `39362f530fbd98a69685baf2abb953232ec0ea4b`, SHA-256 `97c08f2256b2b4ac53336f5a13192dcce181f184cbb59ef8b8c8d6ef2e6bbf12`) also matched all 28 signed-zero modifier cases in FLOAT_MODE 0. The PS4 `cube0`–`cube3` logs (2026-12-29) matched all 32 ordered-axis selections, including infinity ties and quiet NaN signs and payloads. `ps4_gnm_console_cube` checks those exact words before export. The graphics source path still rejects cross-lane masks and lacks SCC and LDS_DIRECT inputs. SHA-256 in opcode order: `5415e46aa3dee93c598a232a3eb36c7c81cd301cc5c8b093f438faebe61fdde7`, `76a7480835ea3b3604a61338cbfe449bd4fbfaee480bd1b74ea8e18d97fa6f43`, `f5bf05150e1328c701c036f04f84669a33f6cebab3694abc5a669774dd8b371b`, `a5ad3afe8e1695374a2a803ecc22b53893e9f3526d10d5fb70ed24fe42941ea2`.
- `vop3:0x150` MULLIT: Sea Islands ch. 12 leaves the exceptional cases unspecified beyond zero multiplication. AMD Evergreen Family ISA §9.2 p. 9-152 (also R700 p. 9-100 and R600 p. 7-99) gives an older-family rule: SRC1 at −MAX, −infinity or NaN, or SRC2 nonpositive or NaN selects −MAX, before the zero-product rule. PS4 `vectors` and `lighting` matched this rule in all 206 MULLIT records, including 21 exceptional triples in all eight OMOD/CLAMP combinations. No output was NaN; input NaNs do not establish output payload policy. The existing PS4 graphics admission still limits all these FP32 forms to FLOAT_MODE 0, IEEE and DX10_CLAMP off.
- PS4, 2026-12-28, `vectors` source `fab9a7347b5c30155ac9fee51bc5981455a2be7b`, results SHA-256 `546e7fef26290e4ac822e8053ba825119d2afc8f93d1adc5b222b52c54674461`, RSRC1 `0x40`, FLOAT_MODE 0. FRACT (`vop1:0x20`, `vop3:0x1a0`) returned `3f7fffff` for `80800000`. Sea Islands ch. 12 defines the fractional part as x−floor(x), mathematically less than one. When nearest-even subtraction rounds that fraction to exactly one, use the measured predecessor of one before OMOD. The `lighting` capture confirmed both forms for `80800001`, `81000000`, `b2ffffff`, `b3000000`, `b3000001`, `b3800000` and `807fffff`: the six normals returned the predecessor of one, while the subnormal flushed to zero. Other outputs, including NaNs, are not capped.
- Wave64 compute, Sea Islands chs. 6, 10, 12–13: `vop1:0x02`, `vop2:0x00`–`0x02`, `vop2:0x23`–`0x24`, `vop3:0x100`–`0x102`, `vop3:0x123`–`0x124`, `vop3:0x182`. LDS_DIRECT in SRC0 stops: this launch has no LDS. No graphics wave placement. READFIRSTLANE when EXEC is empty uses lane zero per ch. 12. READLANE and WRITELANE use the low six bits provisionally. LLVM `87f0227cb60147a26a1eeb4fb06e3b505e9c7261` `VOP2Instructions.td:750–776,2315–2318` and Mesa `d31140da86c68e665afb20119f9248beab56c65b` `aco_validate.cpp:545–549,563–567` allow constant selectors but do not establish wrapping. LLVM disables extended lane encodings despite the ch. 13 entries. Compare both forms on PS4 with distinct lane values, READLANE and WRITELANE selectors 64, 65 and 0xffffffff via SGPR and M0, inline 0, 63 and 64, and READFIRSTLANE with EXEC zero. Record the selected value and all written lanes separately.
- GDS ownership and reset on PS4 are unknown. On an authorized PS4, preload a unique GDS sentinel and compare reads across successive dispatches, distinct queues and contexts, and context/process teardown and recreation; record which boundary preserves, isolates, or clears the bytes.
- Verify: Add separate PS4 synthetic tests for one GNM draw with pixel readback and one pad lifecycle with scripted input; compare each with a public hardware answer if available.

- PS4 `sceVideoOutSetBufferAttribute` models only linear `0x80000000` with aspect zero. Verify the 40-byte record and reserved fields on hardware before extending format, tiling or aspect support.

- PS4 `sceGnmSubmitDone`: a successful synchronous direct submit permits one completion call per pending batch. The PS4 `cube0`–`cube3` captures below required a zero return after `sceGnmSubmitCommandBuffers` and checked the fence separately. They do not establish whether the call waits, what it returns without a prior submit or on a second call, or which queue or thread owns a batch. No matching completed submit is a named stop. Measure return values and independent completion markers across these boundaries before extending this contract.

##### PS4 shader rows awaiting evidence

Each of the 229 partial opcodes appears once. The letters list requirements that must all be met. A console measurement resolves a hardware question, not the implementation or its translated GPU readback.

| Family | Rows | Requirements | Opcode IDs |
| --- | ---: | --- | --- |
| Cube coordinates | 4 | G, S | `vop3:0x144` `vop3:0x145` `vop3:0x146` `vop3:0x147` |
| SAVEEXEC | 8 | G, L | `sop1:0x24` `sop1:0x25` `sop1:0x26` `sop1:0x27` `sop1:0x28` `sop1:0x29` `sop1:0x2a` `sop1:0x2b` |
| Carry and borrow | 12 | G, S, L | `vop2:0x25` `vop2:0x26` `vop2:0x27` `vop2:0x28` `vop2:0x29` `vop2:0x2a` `vop3:0x125` `vop3:0x126` `vop3:0x127` `vop3:0x128` `vop3:0x129` `vop3:0x12a` |
| Integer CMPX (32-bit) | 16 | G, S, L | `vopc:0x90` `vopc:0x91` `vopc:0x92` `vopc:0x93` `vopc:0x94` `vopc:0x95` `vopc:0x96` `vopc:0x97` `vopc:0xd0` `vopc:0xd1` `vopc:0xd2` `vopc:0xd3` `vopc:0xd4` `vopc:0xd5` `vopc:0xd6` `vopc:0xd7` |
| Integer CMPX (64-bit) | 16 | G, S, L, W | `vopc:0xb0` `vopc:0xb1` `vopc:0xb2` `vopc:0xb3` `vopc:0xb4` `vopc:0xb5` `vopc:0xb6` `vopc:0xb7` `vopc:0xf0` `vopc:0xf1` `vopc:0xf2` `vopc:0xf3` `vopc:0xf4` `vopc:0xf5` `vopc:0xf6` `vopc:0xf7` |
| Lane transfers | 12 | G, S, L, I | `vop1:0x02` `vop2:0x00` `vop2:0x01` `vop2:0x02` `vop2:0x23` `vop2:0x24` `vop3:0x100` `vop3:0x101` `vop3:0x102` `vop3:0x123` `vop3:0x124` `vop3:0x182` |
| Floating compares (32-bit) | 64 | G, S, L, E, T | `vopc:0x00` `vopc:0x01` `vopc:0x02` `vopc:0x03` `vopc:0x04` `vopc:0x05` `vopc:0x06` `vopc:0x07` `vopc:0x08` `vopc:0x09` `vopc:0x0a` `vopc:0x0b` `vopc:0x0c` `vopc:0x0d` `vopc:0x0e` `vopc:0x0f` `vopc:0x10` `vopc:0x11` `vopc:0x12` `vopc:0x13` `vopc:0x14` `vopc:0x15` `vopc:0x16` `vopc:0x17` `vopc:0x18` `vopc:0x19` `vopc:0x1a` `vopc:0x1b` `vopc:0x1c` `vopc:0x1d` `vopc:0x1e` `vopc:0x1f` `vopc:0x40` `vopc:0x41` `vopc:0x42` `vopc:0x43` `vopc:0x44` `vopc:0x45` `vopc:0x46` `vopc:0x47` `vopc:0x48` `vopc:0x49` `vopc:0x4a` `vopc:0x4b` `vopc:0x4c` `vopc:0x4d` `vopc:0x4e` `vopc:0x4f` `vopc:0x50` `vopc:0x51` `vopc:0x52` `vopc:0x53` `vopc:0x54` `vopc:0x55` `vopc:0x56` `vopc:0x57` `vopc:0x58` `vopc:0x59` `vopc:0x5a` `vopc:0x5b` `vopc:0x5c` `vopc:0x5d` `vopc:0x5e` `vopc:0x5f` |
| Floating compares (64-bit) | 64 | G, S, L, W, E, T | `vopc:0x20` `vopc:0x21` `vopc:0x22` `vopc:0x23` `vopc:0x24` `vopc:0x25` `vopc:0x26` `vopc:0x27` `vopc:0x28` `vopc:0x29` `vopc:0x2a` `vopc:0x2b` `vopc:0x2c` `vopc:0x2d` `vopc:0x2e` `vopc:0x2f` `vopc:0x30` `vopc:0x31` `vopc:0x32` `vopc:0x33` `vopc:0x34` `vopc:0x35` `vopc:0x36` `vopc:0x37` `vopc:0x38` `vopc:0x39` `vopc:0x3a` `vopc:0x3b` `vopc:0x3c` `vopc:0x3d` `vopc:0x3e` `vopc:0x3f` `vopc:0x60` `vopc:0x61` `vopc:0x62` `vopc:0x63` `vopc:0x64` `vopc:0x65` `vopc:0x66` `vopc:0x67` `vopc:0x68` `vopc:0x69` `vopc:0x6a` `vopc:0x6b` `vopc:0x6c` `vopc:0x6d` `vopc:0x6e` `vopc:0x6f` `vopc:0x70` `vopc:0x71` `vopc:0x72` `vopc:0x73` `vopc:0x74` `vopc:0x75` `vopc:0x76` `vopc:0x77` `vopc:0x78` `vopc:0x79` `vopc:0x7a` `vopc:0x7b` `vopc:0x7c` `vopc:0x7d` `vopc:0x7e` `vopc:0x7f` |
| Scalar loads | 5 | L, O | `smrd:0x00` `smrd:0x01` `smrd:0x02` `smrd:0x03` `smrd:0x04` |
| Scalar immediate | 2 | L, K | `sopk:0x0e` `sopk:0x10` |
| Buffer atomics | 26 | L, A | `mubuf:0x30` `mubuf:0x31` `mubuf:0x32` `mubuf:0x33` `mubuf:0x35` `mubuf:0x36` `mubuf:0x37` `mubuf:0x38` `mubuf:0x39` `mubuf:0x3a` `mubuf:0x3b` `mubuf:0x3c` `mubuf:0x3d` `mubuf:0x50` `mubuf:0x51` `mubuf:0x52` `mubuf:0x53` `mubuf:0x55` `mubuf:0x56` `mubuf:0x57` `mubuf:0x58` `mubuf:0x59` `mubuf:0x5a` `mubuf:0x5b` `mubuf:0x5c` `mubuf:0x5d` |

- **G — Graphics wave placement (196 rows).** On PS4, record both words of entry EXEC, lane number, vertex and instance IDs or pixel coordinates and sample coverage alongside distinct outputs. Vary indexed vertex reuse, instance boundaries, partial waves and triangle edges with helper lanes. Compare masks before and after a divergent predicate and check export routing. The PS5 proof for a lane-local result does not supply a GFX7 launch map.
- **S — Graphics sources.** Sea Islands §6 specifies SCC and zero flags. Compare defined SCC, VCC and EXEC halves and their zero flags against the recorded masks in both stages. For stages with allocated LDS, initialize distinct words, wait, and check M0-selected SRC0 broadcasts against those bytes (§10.3.1). Do not infer contents or masks from a host subgroup.
- **L — Launch scope.** Compare direct dispatches spanning one partial wave, multiple waves in one group and multiple groups in X/Y/Z. Save group and local IDs, entry and final EXEC, both halves of any mask and guarded per-lane results across more than one output window. Verify visibility after completion and no writes for inactive lanes.
- **W — Wide LDS source.** The public direct read supplies one DWORD. Establish whether 64-bit compares accept it and, if so, distinguish zero extension, sign extension, a high-half source and a second word with controlled neighbor values and predicates on both halves. Do not assume a legal encoding from a decoder alone.
- **I — Lane transfers.** Record lane and destination words with indices 0, 31, 32, 63, 64 and 127, empty and sparse EXEC, inline and register selectors, and both encoding forms. Establish accepted encodings before testing unconfirmed forms.
- **E — Sticky exceptions.** With traps disabled, record TRAPSTS before and after quiet NaN, signaling NaN, denormal and normal compares in both widths and both input denormal modes. Isolate active and masked inputs, then follow with a finite compare to test retention. Record result and EXEC independently of status.
- **T — Trap delivery.** The two floating compare rows of the table above list all 128 affected opcodes. There is no established ordinary PS4 program interface for installing a handler and observing enabled exceptions. Delivery is not provable by this program; disabled-trap readings do not settle it.
- **O — Offset units.** For each width compare every loaded word at immediate 16 with SGPR 64 over distinct, bounded inputs at byte offsets 64 and 256.
- **K — Scalar writeback.** Compare destination and SCC for smaller, equal and larger unsigned values against 3; reload the operand without changing SCC and multiply by 3 with and without signed overflow.
- **A — Atomic memory behavior.** Compare returned old values and final bytes with concurrent waves and an independent observer under both SLC settings. Measure TFE on a known nonresident PRT page and distinguish ADDR64 formulas using two owned mapped targets. Without supported residency control and mappings these cases remain unverified.

#### File and wait semantics (medium per family; console parity unverified)

- Missing: The read-only application mount, positioned I/O and descriptor waits serve a subset. Guest signals do not interrupt descriptor waits, and Windows does not implement the POSIX readiness path.
- Why: The same file or wait code can behave differently on different hosts, even after the application starts.
- Where: `runtime/guests/orbis/fs.c`, `runtime/guests/orbis/readiness.c`, `runtime/guests/orbis/kernel.c`.
- Read first: `docs/coverage/orbis/notes.tsv`.
- Verify: Add descriptor, EOF, timeout and signal cases with exact results and explicit refusals for unsupported cases.

### Palm OS (`palm`)

#### First lifted 68k application (large; no hardware baseline for a run)

- Missing: The PDB, PRC and PQA readers and bitmap, font and code discovery tools exist, but discovered 68k app segments are not lifted or run. Palm OS traps and managers have no runtime. PNOlet discovery is not ARM execution support.
- Why: Listing resources and finding entry points does not start an application or service its event loop.
- Where: `guests/palm/formats/`, `guests/palm/analyze/`, `cpus/m68k/`, `docs/coverage/palm/traps.tsv`.
- Read first: `docs/coverage/palm/notes.tsv` for unprocessed relocations and cross-reference bytes.
- Verify: Start with a synthetic 68k PRC, link its discovered segments to a minimal launch and event trap layer, and check a known trap result, exit and unknown-trap diagnostic.

### NEC PC-98 (`pc98`)

#### First V30 program and device timing (large; hardware timing unresolved)

- Missing: Disk, partition, FAT, executable and font ROM readers and parts of the machine (DMA, interrupts, keyboard, clock and beeper) exist, but the V30 guest has no build stage. BIOS/DOS and GDC graphics are not established.
- Why: Parsing a disk and testing individual ports do not execute its programs. Some 8255 and 8259 reads disagree with MAME and lack hardware answers.
- Where: `guests/pc98/formats/`, `runtime/guests/pc98/machine.c`, `runtime/guests/pc98/ppi.c`, `runtime/guests/pc98/pic.c`.
- Read first: `docs/coverage/pc98/notes.tsv` and the linked 8255A/8259A behavior described there.
- Verify: Run an authored program to a known memory write and IRQ return, then check the disputed interrupt edges with a separate hardware probe.

### PC Engine / TurboGrafx-16 (`pce`)

#### SuperGrafx and PSG accuracy (medium per device; hardware unverified)

- Missing: HuCards already import, lift and run with video, joypad and PSG audio; the end-to-end proof is a synthetic headless card. SuperGrafx mixing has register tests but no test card or hardware comparison. PSG noise and LFO and VCE grayscale and RGB levels lack hardware answers.
- Why: Register readback and a base-system frame cannot show correct dual-VDC priority or matching audio and color output.
- Where: `runtime/guests/pce/vpc.c`, `runtime/guests/pce/vce.c`, `runtime/guests/pce/psg.c`, `relift/tests/e2e_pce.rs`.
- Read first: `docs/coverage/pce/notes.tsv`.
- Verify: Use authored overlap and window patterns plus isolated PSG and palette probes; compare rendered pixels or recorded signals, not just register values.

#### CD-ROM and System Card (large; no runnable baseline)

- Missing: The HuCard stage does not boot CD-ROM discs or provide CD-ROM System Card calls.
- Why: Disc software needs a boot and sector path and device timing beyond the cartridge mapper.
- Where: `guests/pce/stage/`, `runtime/guests/pce/`, `docs/coverage/pce/areas.tsv`.
- Verify: Begin with a synthetic disc and authored boot fixture that checks sector reads, end-of-media errors and completion interrupts before adding audio.

### PC-FX (`pcfx`)

#### Disc boot and machine runtime (large; no runnable baseline)

- Missing: BIN/CUE, cooked ISO and raw BIN are inspected, including the boot record and program bytes; CHD is not read. A V810 frontend exists, but there is no PC-FX machine, runtime or build stage.
- Why: Extracting an entry point is not a boot. The program needs memory, interrupts and disc services before it can drive KING, Rainbow or sound.
- Where: `guests/pcfx/formats/`, `cpus/v810/`, `docs/coverage/pcfx/areas.tsv`.
- Read first: `guests/pcfx/README.md` for the boot track and load-range rules.
- Verify: Load and lift an authored boot track at its declared RAM address; check entry, memory results, one interrupt and named refusal of unsupported devices.

### Pokémon Mini (`pokemini`)

#### Interrupts, BIOS and RAM code (large; hardware answers needed for disputed timing)

- Missing: Cartridge import, ahead-of-time lifting and native reset-slot LCD output work. Accepted interrupts and BIOS service transfers still stop by name, and execution from RAM is not wired.
- Why: Programs that depend on timers or system calls cannot continue, and interrupt-priority and acceptance rules differ between the documentation and the PokeMini oracle.
- Where: `guests/pokemini/analyze/`, `runtime/guests/pokemini/irq.c`, `runtime/guests/pokemini/run/`.
- Read first: `docs/coverage/pokemini/notes.tsv` and `check/oracle/pokemini/README.md`.
- Verify: Add a cartridge that lifts an interrupt handler and returns to the interrupted code, plus a separate bounded RAM-copy test. Compare simultaneous-source ordering with a hardware capture.

#### Audio, input and EEPROM in the runner (medium; synthetic first)

- Missing: The timer-driven speaker, key input and EEPROM device models are not wired into the native runner as host audio, host input or persistent saves.
- Why: Headless LCD output alone cannot exercise playing and saving a session.
- Where: `runtime/guests/pokemini/audio.c`, `runtime/guests/pokemini/input.c`, `runtime/guests/pokemini/eeprom.c`, `relift/tests/e2e_pokemini.rs`.
- Verify: Script a key, measure the resulting sample stream, and restart a fixture that writes and reads a known EEPROM value.

### PlayStation 5 (`ps5`)

- **PIX1 device limits.** Private draw preflight covers only the isolated zero-parameter triangle. Detached typed tables are not pipeline admission: a future owner must combine actual stage interfaces, colors, math bank, other descriptors, format tuples and remaining allocation budgets before creating resources.

- **PIX1 private graphics.** Diagnostic-only, one descriptor-free vertex triangle, zero parameters, linear RGBA8 or RGBA16F and sealed copies. The authored RGBA8 nearest level-zero view and queue isolation are assumptions, not a live owner, descriptor decoder, coherent draw seal or proof of console behavior. The authored MRTZ case requires late ALWAYS writes, a separate exact linear D32 witness, no discard and no data sites. No game activation, retries, mesh, other depth tests or extra colors.

- **Yield scheduling.** Native imports still use the host scheduler. Compare equal-priority peers pinned to one core and timestamp an independent publisher against the next guest poll on hardware before assuming a wake bound or adding idle delays. Guest access checks do not pin mappings across a concurrent remap.
- **Native Linux x86-64 imports.** Sharing signal handlers during overlapping guest calls does not prove they can stay installed across host imports. Check nested calls, changes to host signal handlers, the alternate stack, wake mask and thread exit before extending their lifetime. Measure CPU time per crossing separately from frame time.

- A GPU clear replaces the RGBA8 target upload only for a single constant across all active DCC blocks. For formats above 8 bpp a private DCC page proved entirely `ff` needs only the clipped active block count. Mixed pages, including non-`ff` padding, retain the per-block resolver and its refusals. No assumption is made about the frequency of expanded pages on hardware. No guest reads, readbacks or publications are deferred. This does not extend PM4 format acceptance.

- **AGC shadow access ledger (diagnostic only).** `RELIFT_ORBIS_SHADOW=1` follows one isolated GPU-only RGBA8 R_X span at a time, starting **after** eager draw publication. A `chain` means a compatible LOAD was attempted in that DCB, not that it completed or could reuse the bytes. No pin or content version is acquired. The ledger cannot exclude earlier or in-flight accesses, direct CPU instructions, kernel copies or external host views. An unlabeled overlapping AGC read, write or publication stops the candidate as `unknown`. Keep all comparisons, fences and writebacks.
- **Adjacent target census, not permission to reuse.** `RELIFT_ORBIS_PAIRS=1` enables shadow hooks and reports successful adjacent same-target draws within a walk. `observed_possible` requires matching GFX10 single-sample RGBA8 R_X views, no depth/MRT/layers, unchanged expanded active DCC (or none), complete direct GPU-only read/write snapshots and no observed blocker. `proved_keys` counts staged active/origin/constant/other-before/nonexpanded-after/changed-all/unused/unused-nonexpanded-before; `delta` compares previous publication to next input when sizes match. `proved_payload` and `proved_meta` show status:runs/exact-alias-runs/partial/CPU-or-ordinary/wrong-rights/exec/watched at publication and next LOAD, by lifetime and byte offset, capped at 1,024 runs per plane. Split aliases conservatively count as partial. AMM, missing identity and capacity are unknown, never negative alias evidence. `observed_joint` tests a hypothetical two-plane pin allowing exact duplicates; the existing single-span pin cannot grant this. No pin taken.
- **Interval limits.** `observed_gap` counts full boundaries/overlaps/unproved/disjoint by hook, including locked backstop hits as separate observations. Map attempts invalidate subsequent disjointness. LOAD, blend, channel mask and scissor are state, not proof of full pixel coverage. This single-stream census does not establish in-flight exclusion, native CPU or external access, content versions, image residency, durable failure recovery or benefit. Keep every comparison, upload, fence, readback and ordered publication. Overlapping streams can interrupt measurement; lost jobs are not successes.
- `RELIFT_ORBIS_CHECK_WAITS=1` checks recent color writes against texture reads and recognizes a matching wait on the latest end-of-pipe label. Padding or address reuse can give false alarms. The check does not cover CPU, depth, storage or cross-queue accesses. Neither silence nor a warning proves ordering.
- Pinning a direct mapping does not freeze its bytes or make a copy safe to skip.
- DCC, HTILE, depth/stencil, multiple targets, storage images and layered views cannot form a shadow chain. These checks precede mapping classification: a `metadata` stop does not imply CPU invisibility. CPU-visible or aliased spans, AMM/PRT, incomplete identity (including more than 1,024 runs), unknown callbacks and map attempts also block. Even disjoint synchronization and rejected map operations can end a candidate. The last 1,024 results retain per-producer detail between reports; overwritten detail is counted. Before changing behavior, prove concurrent access ordering, alias invalidation and recovery of the successful draw prefix independently of the device.

- **Color read intervals.** Build-only `RL_ORBIS_COPY_READS` adds a read-sensitive check to the two-plane fragment observation. GPU transfer attempts count through all inverse views; queue label reads close the interval even if disjoint. No coverage of all signals, native loans or device loss, no player consumer and no deferred guest visibility.
- **Compute queue visibility.** Worker ACB credits cover accepted FIFO entries and active walks through completion or cancellation, not descriptor access, inline work or future enqueues. A zero count cannot authorize postponed readback. Admission still needs a VM exclusion spanning descriptor access through credit transfer, an authenticated graphics owner and barriers for all memory and lifetime observers. Copies remain eager.
- **Color residency.** Up to eight linear or 64 KiB targets with publication can reuse the matching fenced attachment after rereading every active row or comparing complete saved tiles. A failed tile path loses residency. Scissored copies require native byte layout and viewport-contained bounds; expanded A8, metadata resolves and empty bounds keep full readback. DCC clears remain RGBA8 only. Sampling requires saved tiles and an identical supported view or RGBA8 UNORM to sRGB. The idle target cache limits snapshots to 1/16 of RAM (at most 1 GiB) and image allocations to 1/8 of the largest device-local heap (at most 512 MiB and 1/32 of RAM on shared memory). Missing profile data uses smaller fallback limits. Larger sets can evict one another. These limits are per spare, not process-wide: several active command processors can each hold a spare, so the limits multiply. Only one spare can remain parked between submits.
- **Depth residency.** Retain linear or guarded 64 KiB Z_X depth with matching stencil layout. Re-read both planes and validate all HTILE keys; active depth or stencil clears follow the original expansion and publication and do not seed a resident image. No compressed or mismatched key gains acceptance.
- **Delayed color copies.** Before delaying a copy, keep the last successful draw recoverable even if the next draw fails after changing the attachment. Preserve padding and DCC state, and compare changes against the immediate predecessor. Exclude outstanding CPU access and transient observers throughout the interval. On device loss, no queue may signal completion for data it can no longer publish.
- **GPU timing.** A render-pass timestamp includes both shader and attachment work. Measure transitions, transfers and compute retries separately on matched frames. Timing alone cannot show that a load is redundant, every pixel is overwritten or no observer can see an intermediate result.
- **Descriptor reuse.** A matching descriptor count is not enough to reuse a set. Match the device, layout, binding types, stage flags and immutable samplers, wait for successful completion and rewrite every binding. Do not return a set to the cache after a failed wait.

- `sceKernelGetModuleInfoFromAddr`: a mapped staged image, flag 2 and size 424 currently produce success and only a synthetic handle at +0x108. That is a compatibility rule, not the public probe result. In [orezraey’s PS5 13.60 standalone probe](https://gist.github.com/orezraey/57196301a1f807f8496feaa1113c3471/9e4cde954ad77eeb7618ef57d9ce9dabfe460530#file-pmodinfo-log-L8-L41), flag 2 on main, libkernel and libc returned `0x80020003` and cleared the size; flag 1 on libkernel succeeded. Repeat with a mapped executable and module under the intended loader, two different record fills and both flags. The different caller context justifies neither a universal miss nor filling invented fields.

- Partial `munmap` of direct memory requires one uniform CPU view and host-page alignment. A GPU-only view or a range crossing views is refused. Check a middle split with surviving aliases on console.

- Changing a signal action to ignore clears pending copies in the process, threads and timers. This follows FreeBSD, not a measured PS5 result.

- Controller input uses a virtual pad and integrates the gyroscope for orientation. Verify connection changes, queued reports and motion after a reset on console. The ordinary button mask does not expose Create or PS. Rumble does not implement waveform haptics, the player indicator or controller audio.

- AGC run lifetime: ACB and DCB submission guards do not join surviving guest threads or protect unrelated imports, native memory accesses, VideoOut and process exit across a restart. A host caller without a guest thread is bound only from submission entry.

- AGC ordering and clocks (third-party console measurements, [PS5 Vulkan 7f492b4c](https://raw.githubusercontent.com/mihawk-99/PS5_Vulkan/7f492b4c/docs/HARDWARE_FINDINGS.md), facts only): `HARDWARE_FINDINGS.md:527–541,3315–3322` reports stale rows when a sampling draw followed event 45 `RELEASE_MEM` alone. Event 20 plus a masked `WAIT_REG_MEM64` on its completion word succeeded. A serialized host draw can hide the missing wait; do not infer that a flush by itself orders later texture reads. Compare the same two draws with and without an explicit wait, then repeat across queues.

  `HARDWARE_FINDINGS.md:1062–1073,1083–1087` reports 108,536,495 ticks in 1.0877 s (about 100 MHz) for event 40, data selector **3**. The [first](https://raw.githubusercontent.com/mihawk-99/PS5_Vulkan/7f492b4c/golden/v0-timestamp/v0-timestamp-1.json) and [second](https://raw.githubusercontent.com/mihawk-99/PS5_Vulkan/7f492b4c/golden/v0-timestamp/v0-timestamp-2.json) command captures, lines 51–61, show `0030c528` with `63000000` and `60000000`. This is evidence against 1100 MHz for this packet, not evidence for selector 4, a shared CPU epoch, or the rate under every load. The command captures corroborate the selectors, not elapsed time independently.

- Compute wave identification and shading rate: the same [hardware findings](https://raw.githubusercontent.com/mihawk-99/PS5_Vulkan/7f492b4c/docs/HARDWARE_FINDINGS.md) at 3506–3514 and 3530–3541 report two wave64 groups within a 128-invocation workgroup distinguished by `TG_SIZE` bits 6–11, not 20–24. Compute `TG_SIZE_EN` still stops. This is not the merged graphics wave-index field or evidence of pixel placement. A requested 2×2 pipeline rate still gave 65,536 invocations reading 1×1 on a 256×256 target. That supports fine shading, not the exact contents of unprogrammed VRS registers or ignoring active depth metadata.

- Pixel loops: structured emission covers certified constant-bounded scalar induction with register-only work, position XY or center PARAM0. Loaded limits need a checked draw-time bound. A single FP16 target requires two VGPR pairs from full-coverage PKRTZ on every path and a full compressed DONE VM export. Two-target 0x14 and 0x44 launches require a single-entry terminal export pair, VM first, DONE last, one defined VGPR per enabled FP16 pair or R32 channel, and the matching draw mask. Nested exits across scopes, additional interpolants, masked packing and other packed exports need separate proofs. First-key equality followed by AND_SAVEEXEC can prove progress through a disjoint scalar descriptor read, but that does not prove binding or derivative safety. Only lane-local register bodies with a proven partition and restore can replace the key by its per-pixel value. Direct copies into dead SGPRs or M0 and full waits are local when entry is drained. Relative source reads require a round-local M0 copy of the key; emission also requires a unique constant key, no VGPR index overflow and a defined source. Dynamic indexing, relative writes, other scalar copies and escaping temporaries remain unsupported. Peer-observable mask exits, discard, implicit derivatives, memory effects and descriptor changes need separate proofs. Check mixed lane counts, saved EXEC/VCC and inactive writes against an authored console draw; software and host Vulkan pixels alone do not establish console behavior.

- Sampled FP16 exports follow RDNA 2 §§11.1, 13.9: COMPR selects consecutive halfwords from VSRC0 (RG) and VSRC1 (BA), regardless of producer. Every enabled word must be fully defined and VM-ready on every path. Unsupported formats and split-pair enables still stop.

- The sampled interpolation proof admits a lone P2_F16 result only for the exact half read by V_FMA_MIX_F32 or V_CVT_F32_F16. Unknown selections, pending writes, missing halves at a join and a repeated full-word operand remain refused.

- Sampled VOP1 TRUNC, CEIL, RNDNE, FLOOR and RCP F32 use only checked sources (RDNA 2 §12.8, opcodes 33–36, 42); VOP3 unary output modifiers remain refused. V_CVT_F32_F16 (11) reads the low half in compact form or OP_SEL[0] in VOP3; FLOAT_MODE 0xc0 preserves input FP16 denormals. No V_SIN_F32 approximation; the measured graphics subset is listed above.
- Sampled VOP1 SDWA (RDNA 2 §§6.2.1, 6.8, 12.8, table 88) uses DWORD FP32 for FRACT, TRUNC, CEIL, RNDNE, FLOOR, EXP, LOG, RCP, RSQ and SQRT; CVT_F32_F16 selects either defined word. ABS precedes NEG at source width. Byte selects, SEXT, partial outputs, DST_U, CLAMP, OMOD and inline half constants remain refused.

- Sampled SDWA output modifiers cover RDNA 2 §12.7 ADD, SUB, SUBREV, MUL, MIN and MAX F32 (3–5, 8, 15–16). Only DWORD operands and destination, no SEXT or unused-bit controls, floating ABS/NEG, IEEE off and no output denormals; CLAMP needs the draw key. Other encodings retain their existing checks.
- Sampled FP32 OMOD /2 before CLAMP (RDNA 2 §6.2.2): gfx1036 matched exponent decrement with signed underflow and either zero mapped to +0 on 16,777,216 sampled tuples per wave32/64 and DX10_CLAMP setting, FLOAT_MODE 0xc0, IEEE clear. This compares scaling against native unscaled results for SDWA 3–5, 8, 15–16 and VOP3 331, 337, 340, 343, not the underlying arithmetic or every operand combination. PS5 parity is inferred. Applying the same rule to the finished V_MAD_F32 (321) result is inferred, not measured; gfx1036 has no V_MAD_F32. Separate MUL then ADD is only a proxy.

- Sampled entry EXEC saves can retire complete user SGPRs only at a proved projection. A pending load, a mask straddling the primitive input, a clobbered restore, or any surviving scalar use on an arm or latch still stops. Temporary masks cannot take user words.

- Acyclic sampled shaders can reuse scalar words for frozen descriptors when a load in the straight-line prefix replaces them before the first binding use. A partial replacement does not authorize the other words. Loads after a branch, cyclic replacements and computed samplers still require separate proofs. Undefined helper masks and derivatives, unsupported scalar pair selects, nonordinary guarded samples and live W without an exact inverse remain refusals.
- Sampled pixel loops need one uninterrupted whole-quad interval. The structured image route proves uniform SCC control using the same fixed-point register facts and back-edge progress bounds as arithmetic loops. Loaded bounds must fit the visit budget over their full signed or unsigned domain. Wave-dependent exits, discard and mixed helper cohorts require separate derivative and liveness proofs.
- An explicitly leveled or gradient sample in the exact retirement body must precede the first EXECZ and complete immediately. Descriptors must remain unchanged through the latch. A post-test binding, implicit derivative, gather, or skipped literal still needs an independent proof.
- After exact coverage is restored, a saved EXEC, lane-local CMPX retirement test, EXECZ break and immediate mask restore can use the discard loop emitter when only vector packing and exports remain. A subsequent wave-scalar read, independent forward arm, helper-dependent operation or observation of peers still needs proof.
- Loop image bindings must execute unconditionally in static schedule order. A single loop may replay frozen scalar reads before its first branch and sample only with an unchanged root and index, drained entry and completion, and no bypass. Conditional descriptors, loop-varying reads, skipped offset literals, and interpolation after control entry need independent provenance. Extended image tables retain the runtime's normalized 2D restrictions.

- A first-lane key and a buffer length do not prove that an eight-word image descriptor is safe to read. Relift refuses a sampled loop without a binding for each reachable key. Recording only the keys written by live pixels could miss helper lanes and later keys that depend on earlier samples.

- **PIX1 scalar input sets.** Authored, isolated tests only. Real draws still need complete issue authority, image and sampler ownership, exclusion of external writers and a publication contract. A checked snapshot is not permission to retry.
- **PIX1 issue plans.** Authored only: an explicit empty set or exact scalar pairs from original users or one prior result. The legacy hint triple lacks displacement and dependencies. No live pin, issue authority, writer exclusion, buffer extent or image proof follows from compiler demand.
- **Checked image loop demands.** Only fully checked, invariant sites may first execute after a branch or sample, within 32 refill groups including demand bindings. Changing addresses need distinct per-turn identity; mixed frozen prefixes still need snapshot order. This API does not activate sampled replay in the pixel catalog.
- **Checked image scratch space.** The [checked image path](gpus/amdgpu/src/lower/tx/structured/checkedimage.rs) still refuses ADDTID and GLOBAL, even where the non-image path can prove them safe. `EXTRA_LDS_SIZE` alone does not locate the interpolation data. Prove that every slot fits and cannot overlap live parameters. Even without interpolation, check the M0 offset and wait for pending LDS writes. Every helper that reads a slot needs a prior write on every path. A launch register number alone does not prove a uniform, immutable GLOBAL address.
- **Implicit samples after CMPX.** Restoring EXEC does not restore missing coordinates. Before sampling, show that all four original lanes reach the same sample with defined coordinates, including helpers. A quad vote cannot replace a wave-wide EXECZ test. Removing a wave branch also requires proof that no scalar result, pending load or predicate change can affect later work.
- **First-lane loops.** A key selected from the first active lane can change on the next visit to the same load. Each turn must retire lanes, keep temporary values within their mask and restore the saved mask on exit. A retry limit cannot prove progress. Distinguish requests for different keys and show that a real pixel can report each missing value, even when only a helper needs it.
- **Row shifts.** A DPP16 row shift can read from another quad. Host subgroup membership does not establish guest row order or the Wave64 `PERMLANEX16` source lanes. Before treating a reduced bound as local, trace the saved mask through `S_ORN2_SAVEEXEC` and `V_CNDMASK` and check that each lane tests its own bound before a read, helper operation, loop update or export.
- **Conditional reads.** A known descriptor does not make a skipped image safe to read. Reuse an identical view already required by the draw, or prove that the entire view and its metadata are stable and can be inspected without side effects. Before adding optional chains, defer failures on missing pointers, offsets or samplers until a guest load is known to execute. Never fill a missing link with zero.
- **NGG Wave64 mask regions.** `ngg_wave64_masks` proves only a forward region for supplied, ready register values. Prove wave count, wave index, entry masks and the provenance of every incoming word before using its path for a load or export. Check skipped arms, pending writes, float predicates and group-wide output ownership separately. Neither the amplification ceiling nor a broadcast identifies the live launch.
- **NGG Wave64 integer facts.** [The opt-in proof](gpus/amdgpu/tests/ngg_wave64_alu.rs) tracks ready integer words and masks, not shader admission. Prove float values before using their results for control, addresses or exports. DPP, ambiguous SDWA carry destinations and unmeasured scalar-mask overlaps still stop. For `S_LSHL1_ADD_U32` through `S_LSHL4_ADD_U32`, [word and SCC vectors](gpus/amdgpu/src/lower/tx/structured/predicate_tests/scalar_vectors.tsv) measured on a gfx1036 RDNA 2 GPU include carry from bits shifted out as well as from the addition. These are selected inputs, not PS5 hardware measurements. Check wave entry, memory readiness, synchronization and output ownership separately.
- **NGG reached scalar reads.** `ngg_smem::prove` assumes a linear PS5 scalar buffer holds `NUM_RECORDS × max(stride, 1)` bytes, the compatibility inference in `lower/smem.rs` from RDNA 2 ISA §8.1.8 Table 37, not a scalar OOB result rule (§7.5). Verify that assumption before enabling draws. Prove actual entry and wave inputs, supply immutable mapped answers through the fence and check later descriptor writers separately. Partial spans, other policies, nonzero LGKM retirement and guest reads remain outside this proof.
- **NGG raw Wave64 OFFEN.** `ngg_offen::prove` checks reached DWORD components against supplied ready words and frozen answers, not launch inputs, descriptor provenance, pin ownership or draw execution. Verify linear OOB3 byte bounds and component zeros on the target before activation. Indexed, typed and unaligned loads, wider strides, nonzero VM retirement and output ownership remain separate.
- **Wave64 typed loads.** Ordinary PS5 compute and frozen reads share MTBUF component order and 16-bit normalized and packed formats. The emitter requires a bound linear resource, inline zero SOFFSET and no cache controls or TFE. D16, typed stores and unbound console values remain unproved. This adds no geometry translation: prove descriptor provenance, waits, launch inputs, export ownership and publication before enabling draws.
- **Wave64 indexed and formatted reads.** `ngg_offen::prove_indexed` is conditional on ready input words, separately proved V# provenance and full aligned snapshot words. No draw integration or whole shader gain. Swizzle, D16, unsupported formats, nonzero scalar offset, OOB3 stride above one, unproved word spans, GLOBAL and images remain out of scope.
- **NGG Wave64 first-active offsets.** `ngg_smem::first::prove` requires the complete one- or two-wave group, a private 512-byte LDS block, unique plain B32 stores, a common barrier and full LGKM drains. It does not prove launch facts, a real memory owner, other DS schedules or arbitrary buffer formats. Establish these and the export path before using the offsets in draws.
- **NGG gathers in loaded loops.** A draw-time work bound does not identify which buffer records each iteration reads or whether it reaches `IMAGE_GATHER4_LZ`. Prove the pointer source, selected registers, active lanes and waits on each path. Check the bound view, component, tap order and edge behavior at a nonzero base mip. Pixel gathers do not establish these vertex results.
- **Pixel stores and atomics.** The draw checks for linear `R32_UINT` atomic targets do not cover mixed color and image writes. Prove which lanes write, whether the views overlap and how writes are ordered. An atomic that returns the old value also needs a proof for every use of that value. A no-return atomic does not define a new value in its data register.
- **Repeated depth exports.** `MRTZ repeated` means the [sampled export check](gpus/amdgpu/src/lower/tx/discard.rs) found a second depth target, not that one pixel writes twice. Even an export with no enabled channels needs proof that the path has no surviving lanes and that removing it preserves reads, helper participation and the final depth test.
- **Lane storage.** A nearby `V_WRITELANE_B32` does not establish what a later read sees. Prove that every path writes the same private slot with the required scalar value, with no intervening alias. For a loop that clears the first set bit, check for a nonzero mask before finding the bit and prove that every back edge removes it without adding others.

- **AMPR tracked reattachment (local model).** Same-buffer SetBuffer on a tracked object uses the existing opted-in idle rebind, not an ordinary APR record inferred from leftover bytes. Measure native reuse before and after completion, with and without Reset, and whether mixed ordinary prefixes can precede a counter wait.
- **Inferred first counter copy.** With the AMM window and the exact `sceAmprCommandBufferWriteAddressFromCounter_04_00` opt-in, a mode-zero counter copy may open a fresh list. It reserves 24 bytes and copies the selected counter to aligned 8-byte output at execution, not append. Probe the first-command cursor, counter width and visibility across submission on hardware.
- **AMPR long compact lists (inferred).** `sceAmprCommandBufferWriteAddress_04_00` under its exact opt-in validates and extends more than 4096 bytes of compact writes in buffers up to 64 MiB, also after a bound read. Submit still requires its own opt-in.
- **AMPR counters and APR tickets (local opt-ins, not measured on console).** `sceAmprCommandBufferGetBufferBaseAddress` assumes an attached, accessible buffer and returns its base. `sceAmprCommandBufferWriteCounter_04_00` assumes replace mode on indices 0–127, width selector 1, and a 24-byte private cursor advance; `sceAmprCommandBufferWaitOnCounter_04_00` assumes width 1, indices 0–255, seven inferred comparisons, optional 32-bit mask in stack slot 7, a zero low byte in slot 8, and a 40-byte advance. The guest backing bytes are checked, not populated with guessed packets. The measured portion remains the existing object layout, SetBuffer path and zero-mode WriteAddress packets/reset case ([obSCEne, MIT option](docs/coverage/ps5/ampr-notes.md)). Counter behavior is inferred, not measured on hardware. See AnyPS5 e509348d and drakmor/ampr_emu cfa85df3 as model comparisons; those sources are GPL, not MIT implementation sources.
- **PS5 SCE vector I/O.** `sceKernelReadv`, `sceKernelWritev`, `sceKernelPreadv` and `sceKernelPwritev` require their individual exact `RELIFT_ORBIS_ASSUME` tokens. They use the raw vector transfer path with SCE write permissions and sign-extend SCE errors to `ssize_t` per [orbabi](https://github.com/orbkit-dev/orbabi/blob/fb41baa970f8bb5137d3ba221c95fd0545811f6b/include/prospero/libkernel.h) ([Unlicense](https://github.com/orbkit-dev/orbabi/blob/fb41baa970f8bb5137d3ba221c95fd0545811f6b/LICENSE)). Width is the header author's choice, not measured. Check full RAX on success and failure, pipe behavior, fault order and large transfers on hardware before enabling by default.
- **PS5 address waits remain stopped.** In [orbdata PS5 13.60](https://github.com/orbkit-dev/orbdata/tree/9728a0480de3ba82ed2d764ba5b7b33b697a4278/measured/ps5/libkernel), `core.json` gives `sceKernelSyncOnAddressWait` and `Wait64` the same entry. The five waits (generic, 8, 16, 32, 64) read a four-byte word at argument index 2 and can clear it (`structures.json`); zero and `0x8002003c` are possible results (`values.json`). Measure the full mismatch return with only one high byte different, aligned and misaligned, and the word before/after null, zero, short expiry and early wake. Establish units and remaining-time rounding. With two waiters, measure `Wake` count 1, all, zero and no waiter, return values, cross-width matching, and store/wake racing registration. Do not infer a predicate from an export name.
- **PS5 AIO request and completion ABI.** For read and write, submit two guarded records both together and via `Multiple`. Record offsets, widths and stride of fd, offset, length, buffer, result and IDs. Observe state and byte count per command on EOF, short transfer, bad fd, close/reuse after submit, and cancellation queued versus running. Check priority order against a blocked producer, poll and wait arrays including a timed wait, deletion and subsequent stale IDs. The documented submit selectors alone do not establish any of these records.
- **PS5 APR and AMPR priorities.** The same PS5 13.60 measurement records a read at byte 16 of the APR submit descriptor, not a result layout or scheduling rule. Before admitting another priority, queue two different priorities behind the same blocked producer, reverse their issue order, and check publication order, guarded result bytes on a short and failed read and AMPR cursor movement at submit, release and wait.
- **PS5 kernel AIO settings only.** `sceKernelAioInitializeParam` writes three five-word entries and `sceKernelAioSetParam` validates one per [orbabi](https://github.com/orbkit-dev/orbabi/blob/fb41baa970f8bb5137d3ba221c95fd0545811f6b/include/prospero/libkernel.h) ([Unlicense](https://github.com/orbkit-dev/orbabi/blob/fb41baa970f8bb5137d3ba221c95fd0545811f6b/LICENSE)). Inaccessible storage stops. No submission, priority, poll, wait, cancellation, deletion or engine initialization: measure request stride, completion and ID records, state transitions, timeout units and descriptor lifetime before admitting those imports. Settings do not start I/O.
- **PS5 interleaved AMM lists (local opt-in, inferred).** When a mapping follows a nonmapping command, validate the whole list and output disjointness first, then execute in order. A counter wait retains the completed prefix and may publish a ticket. A failed operation stops without replaying that prefix or issuing completion writes; result and completion writes commit together at the end. Mapping-prefix lists keep their existing atomic batch semantics. Probe mixed-list ordering, failure visibility and waits against a console before relying on this model.
- **PS5 APR reads of pending PRT memory (local opt-in, inferred).** `AprWaitRead` permits a uniform explicit PRT marker during command construction and preflight. A leading counter store may release a submitted AMM list before a wait and read. Execution still requires a writable, nonoverlapping destination and stops by name if backing is absent. Console behavior for a read reached while unbacked, device-only write eligibility and cross-list scheduling are unverified.
- **APR local command execution (separate opt-ins).** `sceKernelAprSubmitCommandBufferAndGetResult` and `sceKernelAprSubmitCommandBufferAndGetId` assume priority 1 and immediate 32-bit outputs (zero status and/or local ticket); `sceKernelAprWaitCommandBuffer` assumes a local ticket and blocks without a wall-clock deadline until completion or session reset. `sceKernelAprSubmitCommandBuffer`, `sceAmprAprCommandBufferReadFile`, `sceAmprCommandBufferWriteAddress_04_00`, and `sceAmprCommandBufferReset` each require their exact token for the added local-list path only; the existing private single-read path is unchanged. The local list supports counter producers and ordered wait/read/inline-signal groups. Reads use existing APR file IDs and host reads. An older blocked list resumes at its next command, not at its first read or signal. No AMM/PRT commands or native APR packets are implemented here. On console, record guarded pointer/return widths, both stack slots and all modes, malformed and insufficient-capacity results, reset/reuse and ticket lifetime; capture backing bytes and cursor before/after each append, then issue two submissions from separate threads and observe status and ticket publication, which FIFO blocks or advances, file and signal visibility at successive waits, and whether a completed ticket can be waited twice. Compare all seven predicates under masked and wraparound values and determine whether APR and AMM really share counters. Host file reads drop the command-list lock; a submitter may still drive ready work synchronously.
- **Local APR failure ordering.** A queued APR error stops the submitter. Another submitter cannot retry the failed command or publish its completion. Previously copied bytes are not rolled back. Native error reporting and ticket behavior after a short read remain unmeasured.
- **PS5 packed APR reads before a wait (local opt-in only).** `AprPackedWait` at mount, `AprReadList` and exact command controls admit one-shot host-recorded reads from a fresh attachment or reset. A counter wait may park after those reads; it still needs a suffix. Plain packed submissions also consume their recording, even on error. No adoption of copied bytes, signal prefixes before waits, same-buffer shortcuts before waits or replay. Bounded to 1,024 attachment records and existing local list limits. Guest storage is borrowed through completion; invisible reuse or write-and-restore cannot be detected. Native command layouts, replay, file error and counter ordering need measurement.

- `sceAmprAmmGiveDirectMemory` and PRT page ownership: measure a successful donation with the exact search range, size, alignment, usage, returned offset and guarded output. Record the native command bytes, cursor and count before and after `MapAsPrt`, `AllocatePaForPrt` and `UnmapToPrt`. Query the same pages and their neighbors before and after submit: establish page granularity, backing offsets, CPU/GPU/AMPR access, alias lifetime, whether unmap preserves a hole and when donated storage can be reused or released. The all-zero refusal in obSCEne de5efc40 `report-20261013-172400.log:26152,26160` does not establish success. drakmor/ampr_emu cfa85df3 `src/ampr_emu_amm.cpp:1146-1158` forwards to the kernel; AnyPS5 e509348d `libkernel/Apr/src/Apr.cpp:1756-1825` models its own pool. Neither proves native packet layout or ownership. A GPU-only direct view is not proof of PRT residency.

- `sceKernelMprotect` on ordinary anonymous `mmap` or file-backed mappings: the [OpenOrbis PS4 header](https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain/blob/master/include/orbis/libkernel.h) and [shadPS4 implementation](https://github.com/shadps4-emu/shadPS4/blob/main/src/core/libraries/kernel/memory.cpp) do not establish PS5 backing policy. Relift's authored import test uses flexible backing for `sceKernelMprotect` and does not assert a PS5 return or stop for the mixed path.
- Physical residency, eviction and cache effects after `madvise`: the [FreeBSD manual](https://man.freebsd.org/cgi/man.cgi?query=madvise&sektion=2) documents advice and error semantics, not console paging policy. The authored test checks `MADV_NORMAL`, invalid advice and visible bytes, not residency or eviction.

- `sceAgcCbSetShRegistersDirect`: measure packet size, cursor and return pointer on PS5 for consecutive, repeated and scattered offsets. The one observed populated call passed ten pairs; argument four held 8. Both public models take only three arguments, so remaining registers are ignored for nonempty arrays. Verify whether the fourth argument actually controls packing. KytyPS5 569ec04d `src/libs/agc.cpp:1889-1941` and AnyPS5 cd120ec5 `core/libs/prx/libSceAgc/Cb/src/Registers.cpp:39-44` and `Command/src/Packet.cpp:349-385` support snapshotting offset/value pairs, merging only ascending unit steps, and returning the first packet. AnyPS5 returns the cursor for empty input, unlike the null in the console probes. Relift limits a snapshot to 64 entries, rejects offsets outside the SH range and does not invoke overflow callbacks.

- `sceAgcDcbWaitUntilSafeForRendering`: measure a queued index, the currently displayed index, a second flip to the same index, and a different index on a PS5. An observed program waits again after alternating indices 0 and 1. AnyPS5 cd120ec5 `core/libs/prx/libSceVideoOut/src/VideoOutDriver.cpp:1007-1016` and shadPS4 c8cca106 `src/core/libraries/videoout/driver.cpp:271-277` clear the previous label on replacement. Relift conservatively waits while the index is current or anywhere in the pending FIFO. The three-second deadline is a host safeguard, not a console timeout. Only the existing measured packet forms are recognized. This does not implement arbitrary release-label reads or waits.

- `scePlayGoInitialize`: measure first and repeated initialization on PS5, with and without chunk metadata. Check the 16-byte input and guarded workspace before and after null, short, exact 2 MiB and larger inputs. KytyPS5 569ec04d `src/libs/libPlayGo.cpp:34-36,86-107`, `src/libs/errno.h:610-611` and SharpEmu c6d304cc `src/SharpEmu.Libs/PlayGo/PlayGoExports.cs:18-26,63-109` agree on the pointer and size fields, minimum and null/short errors. SharpEmu rejects a second initialization; KytyPS5 does not, and its optional fallback can assume a chunk count. AnyPS5 cd120ec5 `core/libs/prx/libScePlayGo/Export.cpp:25,371-376` only checks the outer pointer before setting its flag. These are implementation facts, not console measurements. Relift requires a zero reserved field and a separate readable and writable workspace, retains no guest pointer and writes neither object. Repeated initialization and a valid `scePlayGoOpen` without its exact opt-in stop by name. No chunk or handle is synthesized. Returning `0` for a valid first initialization rests on the three public implementations above, not a console measurement. The retired `RELIFT_ORBIS_ASSUME=scePlayGoInitialize` token does not bypass workspace validation. Initialization establishes library state only; Open still refuses without metadata. Measure both calls separately on full and partial installations.

- PlayGo local teardown and refusal paths: [KytyPS5 569ec04d](https://github.com/KytyPS5/KytyPS5/blob/569ec04d1a77127c601eed522ad5bba187173f9d/src/libs/libPlayGo.cpp#L109-L140) and [SharpEmu c6d304cc](https://github.com/sharpemu/sharpemu/blob/c6d304cc3328bad62cb671327ace181110cf2ddb/src/SharpEmu.Libs/PlayGo/PlayGoExports.cs#L113-L205) agree on Open's null output (`0x80b2000a`) before non-null second argument (`0x80b20004`), the unavailable metadata error, and zero on live Terminate. Relift retires its initialized state atomically. These are compatibility facts, not hardware results. The implementations disagree on cold calls and handle lifetime. With the exact `RELIFT_ORBIS_ASSUME` entry for each call separately, `scePlayGoTerminate` when cold and `scePlayGoOpen` with writable handle storage and null option when cold return `0x80b20005`; when initialized, the latter assumes unavailable metadata (`0x80b2000e`). `scePlayGoClose`, `scePlayGoGetChunkId`, `scePlayGoGetProgress`, `scePlayGoGetToDoList`, `scePlayGoSetInstallSpeed` and `scePlayGoSetToDoList` under their own exact entries return `0x80b20005` when cold or `0x80b20009` for an unissued handle after initialization (SharpEmu lines 186–204, 212–225, 539–550, 583–594, 656–666, 709–719, 731–747; local policy rejects every handle including 1). Open does not yet inspect title chunk metadata. No write, synthetic handle, or install progress. Without those entries the inferred cases stop by name. Measure error precedence, metadata availability, output widths and cold, live and repeated termination on hardware before broadening these paths.

- `scePlayGoOpen`: The initialized refusal reports unsupported chunk metadata, not a failed lookup. The opt-in `0x80b2000e` is an assumption; the mount is not inspected. A missing extracted file does not prove the package has no chunks. Compare a guarded handle with and without a valid chunk table, then repeat Open before and after Close. Check the active language and which bytes count toward progress.

- AGC synchronization audit (baseline `125c68a7330856bcd41c9a336a8d1e06430ccc31`; paths below are relative to `runtime/guests/orbis`):
  - **Opt-in timestamp rate, superseding the baseline clock note below.** `AgcReleaseClock` now scales selector 3 to 100 MHz, not 1100 MHz. [PS5 Vulkan 7f492b4c, hardware findings:1062–1073](https://raw.githubusercontent.com/mihawk-99/PS5_Vulkan/7f492b4c/docs/HARDWARE_FINDINGS.md) reports 108,536,495 ticks in about 1.0877 seconds. The [two](https://raw.githubusercontent.com/mihawk-99/PS5_Vulkan/7f492b4c/golden/v0-timestamp/v0-timestamp-1.json) [captures](https://raw.githubusercontent.com/mihawk-99/PS5_Vulkan/7f492b4c/golden/v0-timestamp/v0-timestamp-2.json) show event 40 (`0030c528`) with selectors `63000000` and `60000000` at lines 51–61. These are two packet forms from one console, not independent rate measurements. Other events using selector 3 inherit the same modeled rate. The shared clock origin and pause behavior remain assumptions. Selector 4 keeps its prior unverified 100 MHz behavior; no other selector or opt-in changes.
  - **`sceAgcDcbAcquireMem` / `sceAgcAcbAcquireMem`.** `agc_builder.c:1018–1069` accepts aligned DCB finite ranges for a small set of controls, including `0x2d388`, and converts call argument `0x190` to packet poll `0x19`; ACB permits only zero ranges. The DCB translation is not a native capture. `pm4_gfx10.c:89–94` checks graphics packet length only; `pm4.c:330–336` restricts the authored MEC path to zero ranges. [AMD PAL](https://github.com/GPUOpen-Drivers/pal/blob/c5e800072a32f68b6ccc4422936d96167c6e0728/src/core/hw/gfxip/gfx9/gfx9CmdUtil.cpp#L614-L711) uses 256-byte units; [Mesa's field definitions](https://github.com/chaotic-cx/mesa-mirror/blob/f31412a27a9ffe69ea54b7d2c1c8a3651e1ab39d/src/amd/registers/pkt3.json#L254-L271) distinguish GL1/GL2 ranged controls: `0x2d388` invalidates GLK/GLV/GL1 and writes back and invalidates GL2 in reverse sequence. [Mesa's cache-only acquire](https://github.com/chaotic-cx/mesa-mirror/blob/f31412a27a9ffe69ea54b7d2c1c8a3651e1ab39d/src/amd/common/ac_cmdbuf_cp.c#L429-L459) does not wait for idle. On console capture all eight DWORDs on DCB and ACB, poll zero and `0x190`, CB and DB forms, finite sizes at 1 MiB and above, and the full-range control. Prime lines inside, just outside, and at each boundary; check both visibility and latency after a separately timed producer publication. Confirm the poll conversion and DB substitution and vary poll while holding the range and producer timing fixed. A stale line may show as missing geometry or flicker; accidental whole-cache behavior may show only as a stall.
  - **`sceAgcCbReleaseMem`, EOP patches and clocks.** `agc_builder.c:1088–1103` admits no payload or interrupt; `pm4_gfx10.c:58–86` writes immediate data or invokes a GPU timestamp callback before interrupt, rejects a missing clock, and does not implement system-clock selector 4. The two patch imports retain their named stops without their exact local controls. [PAL's release builder](https://github.com/GPUOpen-Drivers/pal/blob/c5e800072a32f68b6ccc4422936d96167c6e0728/src/core/hw/gfxip/gfx9/gfx9CmdUtil.cpp#L3428-L3530) separates event, destination, interrupt and payload; [PAL's selectors](https://github.com/GPUOpen-Drivers/pal/blob/c5e800072a32f68b6ccc4422936d96167c6e0728/src/core/hw/gfxip/gfx9/chip/gfx9_plus_merged_f32_me_pm4_packets.h#L2649-L2657) distinguish GPU and system clocks but establish neither a guest TSC epoch nor 1100 MHz and 100 MHz rates. On console capture both patch deltas on guarded packets with old/new address and data different, before and after submit. Observe the fence, command-fetch marker and consumer visibility separately. Bracket paired GPU/system samples with CPU monotonic/TSC samples over several intervals, loads, process restarts and cold boots; fit each rate and origin with error bounds. Wrong timing gives spurious timeouts or bad frame pacing; a wrong mask or publication point can signal the wrong queue or make it hang.
  - **AGC indirect draws.** `sceAgcDcbDrawIndexIndirectMulti` and `sceAgcDcbDrawIndirectMulti` require their own local controls. [obSCEne de5efc40:23715–23737](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261013-172400.log#L23715-L23737) measures the indexed 16-word envelope for offsets zero and 4096 only. The non-indexed tags and nonzero inputs are inferred from the sibling, OpenAGC 3c7e8072 include/agcdriver.h:314–325 and [PAL's graphics multi packets](https://github.com/GPUOpen-Drivers/pal/blob/c5e800072a32f68b6ccc4422936d96167c6e0728/src/core/hw/gfxip/gfx9/gfx9CmdUtil.cpp#L1785-L1901). Require zero modifier, zero vertex and first-instance bases, disabled draw-index output and 0x280 locations. Local limit 65,536 records with nonoverlapping strides and 32-bit offsets. Multi-draw validates each record as it executes. If a bad record stops the packet, earlier records have already executed and are not rolled back. Measure both builders with a nonzero modifier, nonzero record bases and count below and above the cap. Separate COUNT_MULTI opcodes and mesh dispatch are not covered.
  - **AGC indirect dispatch.** `sceAgcDcbDispatchIndirect` permits other aligned byte offsets only under its exact control; the ACB absolute form is unchanged. Need measured nonzero DCB offsets beyond 4096 and a distinct documented ABI before admitting multi or counted compute dispatch.
  - **`sceAgcDcbCondExec` / `sceAgcAcbCondExec`.** Each exact opt-in permits a 32-bit memory test and a 14-bit following dword span within the current IB. Zero skips without reading the skipped words. The raw ACB capacity and five-word return are assumptions (OpenAGC 3c7e8072 src/acb.c:160–182); [PAL c5e80007](https://github.com/GPUOpen-Drivers/pal/blob/c5e800072a32f68b6ccc4422936d96167c6e0728/src/core/hw/gfxip/gfx9/gfx9CmdUtil.cpp#L878-L897) supports the packet, not that ABI. Confirm both outcomes and cursor rules on hardware.
  - **`sceAgcDcbSetPredication`.** [obSCEne de5efc40:24757–24766](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261013-172400.log#L24757-L24766) shows clear forms only. The opt-in assumes OpenAGC 3c7e8072 include/agcdriver.h:327–329 argument order and PAL c5e80007 gfx9CmdUtil.cpp:4100–4160 boolean32/64 forms. Sample once at setup and gate marked draw, dispatch and data packets within one submit. Z-pass, primitive counts, continuation and cross-submit state need evidence; measure label changes between setup and use.
  - **`sceAgcDriverAddEqEvent`.** Exact opt-in: one live queue, event ID zero, 32-bit userdata. [obSCEne de5efc40 hardware log:14346–14374](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261013-172400.log#L14346-L14374), probe agc.c:6014–6023: release control 0x06200504/0x42000000, context zero, filter -14, flags 0x20, data 0xff00. Delivery follows the label write, not registration; no timing parity. Queue deletion removes the subscription. A missing subscriber can stop after publication. Measure other event IDs, duplicate and deletion results, context routing, coalescing, ACB and wider userdata before expanding.
  - **`sceAgcDcbWaitRegMem`.** The exact `RELIFT_ORBIS_ASSUME` entry `sceAgcDcbWaitRegMem` permits an assumed DCB memory-comparison ABI. obSCEne `de5efc40:19090–19102` documents DCB tags; its complete nonzero argument mapping is not measured. The ordered gfx10 walker accepts only the complete tagged 32/64-bit forms (mask applied to memory, not the reference). Pending comparisons block later packets with a local one-second timeout; synchronous DCB and ACB submissions hold `g_submit` across the walk. A producer that needs this mutex cannot satisfy the comparison before timeout. Each sample drops the memory lock before sleeping; a CPU store can still make progress. Independent GPU producers need worker mode. [AMD PAL (MIT) ME packets](https://github.com/GPUOpen-Drivers/pal/blob/c5e800072a32f68b6ccc4422936d96167c6e0728/src/core/hw/gfxip/gfx9/chip/gfx9_plus_merged_f32_me_pm4_packets.h#L3165-L3460) document comparison, space, width, cache, label, reference, mask and poll, not the AGC tags or argument mapping. Capture guarded output and return for both widths, all compare functions and independent policy/poll values; vary memory and reference bits outside the mask separately. Capture producer store, satisfied transition and tail marker for an initially false wait from a separate queue.
  - **`sceAgcAcbWriteData` / `sceAgcAcbWaitRegMem`.** The exact `RELIFT_ORBIS_ASSUME` entry `sceAgcAcbWriteData` permits only assumed dst=2, policy=0, increment bit=0, confirm=1, count=1. This is the one command shape existing `sceAgcDriverSubmitAcb` already executes (`0xc0033700 0x00100200`), not a measured argument mapping. [AMD PAL (MIT) MEC packets](https://github.com/GPUOpen-Drivers/pal/blob/c5e800072a32f68b6ccc4422936d96167c6e0728/src/core/hw/gfxip/gfx9/chip/gfx9_plus_merged_f32_mec_pm4_packets.h#L2574-L2669) document these fields. The default submit is still a single label. Exact `sceAgcDriverSubmitAcb` permits a bounded local stream of that write, the authored MEC subset and tagged ACB waits (also require `sceAgcAcbWaitRegMem`). `AgcQueueWorkers` gives the six IDs separate FIFO workers with a bounded wait; synchronous and mapped MEC waits also poll for up to one second. A fresh register file per submit, the dword ceiling, host ordering and the composition of these packets are local assumptions, not firmware measurements. Graphics packets, nonzero acquire ranges and unsupported events stop at their packet; earlier packets may already have published. On console capture exact builder bytes, return and destination guards for the admitted form and vary dst, policy, fixed-address bit, confirmation and count one at a time; separately measure ACB waits against a later graphics-queue producer and read a trailing marker.
  - **Inferred AGC argument widths and empty jump patches.** Each requires its own exact `RELIFT_ORBIS_ASSUME` entry. `sceAgcDcbRewind` and `sceAgcDcbSetBaseIndirectArgs` take the low 32 bits of the state and shader selector respectively. `sceAgcCbReleaseMem` recognizes empty event 0/1 after narrowing event, destination, policy, select and interrupt to bytes, GCR, offset and count to 16 bits and context to 32 bits; address and data remain full width. `sceAgcJumpPatchSetTarget_0300` can restore a zero-length placeholder with a null or aligned 48-bit target. Submission still rejects an empty IB. Probe dirty upper bits separately and capture a clear/repatch cycle before submit.
  - **`sceAgcJumpPatchSetTarget_0300` / REWIND.** The exact `RELIFT_ORBIS_ASSUME` entry `sceAgcJumpPatchSetTarget_0300` permits an in-place direct-IB patch of the address, cache policy and dword count only, for the three control patterns emitted by the jump builders `0x0f200000`, `0x0f300000`, and `0x0f900000`. Existing jump producers and the generic gfx10 nested/tail chain logic stay in place; authored MEC still refuses those packets. [AMD PAL (MIT) PFP packets](https://github.com/GPUOpen-Drivers/pal/blob/c5e800072a32f68b6ccc4422936d96167c6e0728/src/core/hw/gfxip/gfx9/chip/gfx9_plus_merged_f32_pfp_pm4_packets.h#L2545-L2593) define the field layout, not the patch ABI. [PAL REWIND](https://github.com/GPUOpen-Drivers/pal/blob/c5e800072a32f68b6ccc4422936d96167c6e0728/src/core/hw/gfxip/gfx9/gfx9CmdUtil.cpp#L3540-L3560) reloads following command data, not producer completion; the REWIND patch still stops without its exact local control. Capture guarded REWIND/jump patches pre-submit and live with distinct old/new address, length, and continuation markers, for each producer and both chain dispositions; vary release/acquire independently and record changed bits, return and packet-fetch order.
  - **Partial flush.** `pm4_gfx10.c:190–203` accepts only selected graphics events, including CS/VS/PS partial flush; `pm4.c:324–325` permits just `0x407` for authored MEC, with synchronous callbacks rather than hardware preemption. [PAL](https://github.com/GPUOpen-Drivers/pal/blob/c5e800072a32f68b6ccc4422936d96167c6e0728/src/core/hw/gfxip/gfx9/gfx9CmdUtil.cpp#L409-L440) documents async-compute early completion with wave save/restore on some PC firmware; its firmware cutoffs are not PS5 evidence. Time a tail marker relative to the last producer wave and independently read the producer's data on the other queue, on graphics and actual async compute separately, with preemption if available. Compare with an EOP release plus an explicit wait. An early return can reveal incomplete effects or stale data; a stronger substitute may introduce a stall.
  - **`sceAgcDcbCopyData` / `sceAgcAcbCopyData`.** Exact opt-ins assume the argument orders from OpenAGC 3c7e8072 include/agcdriver.h:383–385,527–529; DCB uses a cursor, ACB a raw buffer and dword capacity with six returned (src/acb.c:183–218). Control fields follow AMD PAL c5e80007 ME/MEC COPY_DATA, not the incompatible third-party encodings. Only confirmed writes of aligned words or doublewords to L2 from L2 or immediate data run. ACB builder accepts only L2 sources; no register, counter or GDS model. Measure each selector, capacity and return before promoting.
  - **`sceAgcDcbDmaData` / `sceAgcSuspendPoint`.** The assumed synchronous DCB L2 copy accepts nonzero 26-bit byte lengths and byte addresses. Raw DMA also accepts direct memory, aligned word fills and the graphics zero-byte drain. The walker always finishes synchronously, even with DIS_WC (bit 31 of the count word) set. Builder range validation calls `fragment_write_locked` on the destination before execution and can evict a retained image early. The equivalent MEC packet requires `sceAgcAcbDmaData` and no CP_SYNC. [PAL](https://github.com/GPUOpen-Drivers/pal/blob/c5e800072a32f68b6ccc4422936d96167c6e0728/src/core/hw/gfxip/gfx9/gfx9CmdUtil.cpp#L2229-L2318) and [Mesa](https://github.com/chaotic-cx/mesa-mirror/blob/466b755bf3dfa5470c7de5b6abd4579567d7ff31/src/amd/vulkan/radv_cp_dma.c#L48-L304) establish the packet, not the argument mapping. Unordered copies, direct-view crossings, overlaps, GDS, register and indirect addressing remain refused. `sceAgcAcbDmaData` builder remains unbound: OpenAGC 3c7e8072 src/acb.c:219–250 needs eight words against seven reserved. Measure a guarded seven-word output and return first. SuspendPoint still stops without its exact local control. [PAL's DMA builder and drain](https://github.com/GPUOpen-Drivers/pal/blob/c5e800072a32f68b6ccc4422936d96167c6e0728/src/core/hw/gfxip/gfx9/gfx9CmdUtil.cpp#L4340-L4357) distinguish CP completion from CPU or global visibility; they do not identify a PS5 call or support a packetless SuspendPoint no-op. Capture guarded nonzero copies, immediate fill and zero-byte calls and compare a dependent DMA, a shader consumer and a CPU read after console completion. Compare stream changes, return and submission/scheduler metadata for SuspendPoint with outstanding work and a controlled suspend/resume; bracketing markers reveal loss, repetition or reordering even if no packet was emitted.

- `sceAppContentDownloadDataGetAvailableSpaceKb`: measure the return and guarded output on PS5 for missing, zero and positive `downloadDataSize`, before and after adding directories and files of 1, 1023, 1024 and 1025 bytes. Compare the declared size, used bytes and returned KiB against the full and over-quota cases and a nearly full volume. Confirm units, rounding, initialization and invalid pointers. AnyPS5 cd120ec5 `core/libs/prx/libkernel/AppMetadata/include/ParamJsonParser.hpp:13`, `src/ParamJsonParser.cpp:363-371`, `src/AppMetadata.cpp:122-129` and `core/libs/prx/libSceAppContent/Export.cpp:25,95-97,339-372` model a positive MiB quota and per-file KiB rounding. KytyPS5 569ec04d `src/libs/libAppContent.cpp:23,129-161,261` and SharpEmu c6d304cc `src/SharpEmu.Libs/AppContent/AppContentExports.cs:161-201` use host space instead. These are implementation facts only. Relift queries a pinned title directory without creating it or reading file contents. The POSIX scan stops on links, special files, more than 65536 entries or more than 16 directory levels including the root. A scan is not atomic against concurrent writes. Windows and missing mounts stop by name.

- `sceSystemServicePowerTick` (`XbbJC3E+L5M`) reports activity to a console with no modeled idle timer or automatic standby. KytyPS5 569ec04d `src/libs/libSystemService.cpp:224-228,547` and AnyPS5 cd120ec5 `core/libs/prx/libSceSystemService/Export.cpp:682-684`, `SystemService.hpp:17` model a no-argument call returning zero. These are GPL-2.0 implementation facts only. Neither README credits the other or a shared source for this call; KytyPS5 credits the original Kyty and shadPS4. Measure the return for this exact NID on PS5 and compare time to dimming and automatic standby with and without periodic ticks at identical display and power settings. The call does not change host power policy.

- `sceSystemServiceGetDisplaySafeAreaInfo` models a full-screen display, not a console reading. The console ratio follows the display area setting. KytyPS5 569ec04d (GPL-2.0), `src/libs/libSystemService.cpp:73-76,173-183,542` and `src/libs/errno.h:373`, and SharpEmu c6d304cc (GPL-2.0-or-later), `src/SharpEmu.Libs/SystemService/SystemServiceExports.cs:13-16,216-235`, agree on null `0x80A10003`, the 132-byte record and a successful ratio of 1.0. They differ on the 128 reserved bytes: KytyPS5 leaves them alone, SharpEmu clears them. Both projects cite the original Kyty; these are implementation facts, not independent console measurements. Relift requires the complete output record to be writable before writing only the ratio, so a truncated object cannot receive a partial result. Unwritable records stop by name. Measure the return and changed bytes of guarded records with two different fills at full and reduced display areas on PS5, plus null and protected outputs. PS4 has the same export in shadPS4 c8cca106 `src/core/libraries/system/systemservice.cpp:1903-1910,3085`; this binding is PS5 only.

- PS5 compute writeback: the synthetic probes check separate RX code and RW data as well as an unwatched RWX destination. No console measurement establishes whether a program can submit compute work to executable memory. Compare both layouts on hardware without overwriting linked or watched code.

- A CPU store racing an unfinished draw's descriptor or constant reads is a guest error. The runtime does not detect it or make the snapshot atomic.

- A lane-independent single FP16_ABGR export of RG alone requires an unblended RG8 target with both shader and target masks set to RG. RG16F, wider targets and masked subchannels still need separate attachment and blending proofs.

- Without a frozen snapshot, a discard shader targeting one FP16_ABGR or 32_ABGR attachment must export every channel of MRT0 on its live path. Partial exports need a per-variant channel mask and a draw-time proof for both stored channels and blend inputs.

- Opaque FP16_ABGR to RGBA8 UNORM needs a console readback. mihawk-99/PS5_Vulkan 7f492b4c `docs/HARDWARE_FINDINGS.md:143–166,1499–1528,2045–2047` measures export 4 with blending and a solid RGBA8 target with the legacy export, not their combination. Measure compressed MRT0 with both masks 15, blend disabled, standard channel order and copy ROP. Compare every byte, including alpha and row padding, to independently rounded half-to-UNORM values.

- `sceSslTerm`: only an isolated local pool is supported. SharpEmu c6d304cc `src/SharpEmu.Libs/Network/SslExports.cs:11,42–55` and AnyPS5 cd120ec5 `core/libs/prx/libSceSsl/Export.cpp:53,792–799` agree on the ID, invalid-ID code and release; independence unproven. Probe a disposable pool before and after closing an HTTP/2 child and repeat termination with the same ID.

- `sceHttpUriEscape`: KytyPS5 d3e325159e `src/libs/libHttp.cpp:285–331` and AnyPS5 cd120ec5 `core/libs/prx/libSceHttp/src/Uri.cpp:62–71,356–370,453–478` agree on complete outputs and size queries; independence unproven. Probe guarded capacities around the terminator and around each escape, with and without a size result. Check `~` and `*` across SDKs, both outputs null, overlap and inputs over 4095 bytes. Those shapes stop.
- `sceNpEntitlementAccessGetAddcontEntitlementInfoList`: the exact `RELIFT_ORBIS_ASSUME` entry of the same name enables a local, label-zero count query with a null list, zero list length and writable `uint32_t` output. Relift warns, writes exactly four zero bytes and returns zero without creating any entitlement. The motivating result was observed in a private Relift compatibility run, not on console. [SharpEmu c6d304cc](https://github.com/sharpemu/sharpemu/blob/c6d304cc/src/SharpEmu.Libs/Np/NpEntitlementAccessExports.cs#L120-L171) supplies count-width facts; [shadPS4 d4d90f3e](https://github.com/shadps4-emu/shadPS4/blob/d4d90f3e/src/core/libraries/app_content/app_content.cpp#L285-L325) is a PS4 AppContent comparison, not the same export. The [obSCEne PS5 12.40 report](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261018-gt14-census.log#L1570-L1577) does not bind Initialize. Initialization remains a named stop, and the opt-in neither requires nor synthesizes initialization status. On console measure the count query in fresh processes before and after successful Init, and compare output guards and return codes for null, read-only and valid outputs. Other labels, lists, ownership and consumption remain unsupported.
- PS5 `libSceAcm`: no console result is established for these six imports. Both the local model and the diagnostic argument shapes are inferred, not measured on a console. No compatible external source was used. The exact `sceAcmContextCreate` entry in `RELIFT_ORBIS_ASSUME` allows a nonzero process-local 32-bit identity to be written little-endian to a writable output, and returns zero for identity allocation only. There is no DSP context behind that identity. Confirm the status, byte width, uniqueness, limits, and process lifetime using guarded outputs across repeated creates and fresh processes; include null, read-only, and page-straddling destinations.
- `sceAcmContextDestroy`, `sceAcmBatchStartBuffers`, `sceAcmBatchWait`, `sceAcm_ConvReverb_SharedInput`, and `sceAcm_FFT` always stop by name. With the corresponding exact `RELIFT_ORBIS_ASSUME` entry, the stop adds inferred register/stack argument classes without dumping data, writing outputs, destroying an identity, or submitting or completing a batch. Each enabled path warns once per host process. Measure destroy with live, zero, never-issued and duplicate IDs; submit and wait a guarded known job, compare result/error bytes and completion timing (including zero, finite and maximum waits); and establish the descriptor and stack layouts, buffer sizes, formats and flags with impulse and other synthetic vectors before implementing either DSP operation.

- `sceNpUniversalDataSystemDestroyContext`: AnyPS5 cd120ec5 `core/libs/prx/libSceNpUniversalDataSystem/src/Context.cpp:58` and SharpEmu c6d304cc `src/SharpEmu.Libs/Np/NpUniversalDataSystemState.cs:105–110` remove a live ID. Independence unproven for these UDS checks. Probe duplicate and unissued IDs while another context remains live.
- `sceNpUniversalDataSystemDestroyEvent`: AnyPS5 `src/Event.cpp:110` in that library and KytyPS5 `src/libs/libTrophy.cpp:813` release a live event. Probe a second destroy and whether an unrelated event and its properties survive.
- `sceNpUniversalDataSystemTerminate`: AnyPS5 `src/System.cpp:45` and SharpEmu `NpUniversalDataSystemState.cs:81–87`, `NpUniversalDataSystemExports.cs:46` reset initialized state. Probe with each child type live, then repeat termination and reinitialize. Only childless teardown is supported.

- Save search (`sceSaveDataDirNameSearch`): only a missing or empty local save scope is handled. No console measurement; independence unproven. KytyPS5 d3e325159e `src/libs/libSaveData.cpp:34–89,581–690` and SharpEmu c6d304cc `src/SharpEmu.Libs/SaveData/SaveDataExports.cs:25–35,698–748,1057–1092,1308–1324` agree on the live fields and empty counts. Both cite the original Kyty or shadPS4 for other work. Only KytyPS5 names the trailing condition bytes 32–63 and result bytes 40–55 (including padding). On an authorized console use an authored offline title and disposable synthetic slots:
  - Repeat an empty search with both counts prefilled and guard every output. Record firmware, status and changed byte offsets. Repeat with each trailing range varied separately to check validation and writes. Compare a full filter ending in NUL with an unterminated record and a shorter terminated span against a page boundary.
  - Create two known slots in the fixture. Compare capacities zero, one and two, exact and wildcard filters, with and without parameter and info arrays. Check hit and returned counts, output strides and untouched guards. Reverse every sort key and tie two values to establish tie order.
  - Compare implicit and explicit fixture title and separately controlled local users, including a signed-out user. Record only return codes and synthetic counts, never private save contents or identifiers.

#### SaveData memory compatibility and console gaps

Five initialized calls (Setup, Get, Set, Sync and GetEventResult) are behind `RELIFT_ORBIS_ASSUME=save-memory`. Existing measured pre-initialization shapes keep their exact checks. This model does not use game data or claim console ABI parity.

#### Sources (facts only)

- [KytyPS5 `libSaveData.cpp`, 569ec04d1a77127c601eed522ad5bba187173f9d](https://github.com/KytyPS5/KytyPS5/blob/569ec04d1a77127c601eed522ad5bba187173f9d/src/libs/libSaveData.cpp), GPL-2.0 ([license](https://github.com/KytyPS5/KytyPS5/blob/569ec04d1a77127c601eed522ad5bba187173f9d/LICENSE)): record layouts, slot/count fields, missing-memory status, Set persistence, and Sync scheduling uncertainty.
- [SharpEmu `SaveDataExports.cs`, c6d304cc3328bad62cb671327ace181110cf2ddb](https://github.com/sharpemu/sharpemu/blob/c6d304cc3328bad62cb671327ace181110cf2ddb/src/SharpEmu.Libs/SaveData/SaveDataExports.cs), GPL-2.0-or-later from the file SPDX header: independent confirmation of Setup user/size/result, Get and Set user/descriptor, descriptor buffer/size/offset, Sync user, success and missing-memory status. Its per-user model does not corroborate per-slot semantics.
- [shadPS4 save-data module, d4d90f3e2d2ae4fe396c881f36c6590278020256](https://github.com/shadps4-emu/shadPS4/tree/d4d90f3e2d2ae4fe396c881f36c6590278020256/src/core/libraries/save_data), GPL-2.0 ([license](https://github.com/shadps4-emu/shadPS4/blob/d4d90f3e2d2ae4fe396c881f36c6590278020256/LICENSE)): predecessor corroboration for slot positions and candidate reserved spans, not proof of PS5 tails.
- [obSCEne, de5efc406319ade18df00654025494804405a7fb](https://github.com/project-oops/obSCEne/tree/de5efc406319ade18df00654025494804405a7fb), MIT OR Apache-2.0: authored probe records show the pre-initialization failures already known to relift. Initialized probes used different record shapes and do not establish a successful ABI or round trip.

#### Setup flags and metadata compatibility subset

KytyPS5 `src/libs/libSaveData.cpp:261–262,735–737` names bit 0 `SET_PARAM`, bit 1 `DOUBLE_BUFFER`, and admits any subset of those two bits. It uses bit 1 for aggregate quota accounting (`758–765`), without changing the guest-visible size, and copies an initial param only on a new save with a non-NULL pointer and bit 0 set (`767–780`). The PS4 predecessor names these bits and a separate, unmodeled `UNLOCK_LIMITATIONS` bit (`savedata.cpp:41–45`). Relift accepts flags 0–3 with a NULL icon and zero icon size, persists the flags, and uses its existing work/stage/live journal instead of introducing a second guest-visible buffer or claiming the inferred quota policy.

KytyPS5 lines `817–826,862–887` permit Get/Set param only when bit 0 was set at Setup. A NULL descriptor in Get means metadata-only output; a NULL descriptor with count zero and a non-NULL param in Set means metadata-only replacement. The metadata record is persisted with the same journal generation as data. As in KytyPS5 line `886`, the input mtime is replaced with host Unix time in seconds on Set; a fresh metadata record starts with zero mtime and the compatibility project's default title. A non-NULL initial param requires bit 0 and the same validated record as Set; only creation copies it and clears mtime (KytyPS5 lines 775–780). Reopening does not update existing metadata or add options to a legacy payload-only slot. All icon pointers still stop. Relift does not claim the console's canonicalization of string tails or its clock policy.

#### Requires a valid authored console probe

- Setup: nullable output and bytes written; options, icon sizing, initial metadata/icon records, actual upper size, first-use fill, resize/shrink behavior and return statuses; result reserved bytes beyond `existedSize`.
- Get / Set: offsets and span alignment/signedness; null and zero-length semantics; bounds and inaccessible pointer error order/codes; maximum transfer length; implicit zero count, scatter stride, allowed counts and atomicity; timestamp semantics, param text normalization, initial param and icons; padding and the Set tail after offset 64 (the predecessor has a different size).
- Sync and event result: Relift posts a type-3 completion only for default slot zero after a committed-state readiness check; polling requires a null filter and writes 104 bytes. The host queue capacity is a safeguard, not an inferred console maximum. Compare filter precedence, option meanings, slot scope, event delivery/content, immediate versus deferred persistence, result precedence, and concurrent operations. Filters, nonzero options and nonzero slots stop by name.
- Lifecycle: profile and user authorization, slot range and isolation, access after process restart without a new Setup, termination, interactions with other save APIs, and firmware variation.
- Return codes: `0` and `0x809f0012` for modeled success and unready records are cross-project evidence, not a successful console fixture. A malformed hardware probe has also returned `0x809f0012`; it cannot establish which valid shapes get that result. Unknown conditions stop rather than inventing error numbers.

#### Host contract

Setup and Set use journal commits with a pinned host-derived title directory and numeric user/slot key. Sync is a readiness check for already committed writes. The journal's durable marker is the recovery boundary: an interruption before that marker leaves the old generation readable; once a complete new generation is selected by the durable marker, reopening recovers the new generation even before rename completes. On POSIX, sync the containing path to the filesystem boundary before opening the slot, including on retry. On Windows, create missing path components with [FILE_WRITE_THROUGH](https://learn.microsoft.com/en-us/windows/win32/api/winternl/nf-winternl-ntcreatefile) and flush the pinned save directory and journal directories through writable handles reopened with backup semantics. File commits use the CRT `_commit` and directory commits require [FlushFileBuffers](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-flushfilebuffers); a failed reopen or flush is not success. Storage must honor [metadata write-through](https://learn.microsoft.com/en-us/windows/win32/fileio/file-caching), file and directory flushes and atomic same-directory renames. Linux tests interrupt creation and replacement at wrapped host mutations and syncs; this is not physical power-loss testing. Host transaction semantics are not a claim about console power-loss timing. Setup refuses an existing empty payload or orphaned sidecars rather than silently rebuilding them. Setup, Get, Set and Sync validate the stored param against the setup flags, even for data-only requests. Legacy nonempty payloads without either sidecar remain readable; there is no checksum to detect arbitrary payload changes.

#### Remaining SaveData calls

K = KytyPS5, `569ec04d1a77127c601eed522ad5bba187173f9d`, GPL-2.0, `src/libs/libSaveData.cpp`; S = SharpEmu, `c6d304cc3328bad62cb671327ace181110cf2ddb`, GPL-2.0-or-later, `src/SharpEmu.Libs/SaveData/SaveDataExports.cs`. Pinned links and licenses are in the save-memory GAPS. H = [obSCEne hardware report](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261014-004800.log), PS5 12.40, MIT OR Apache-2.0. `bound=0`/`resolved=0` means the report could not call the export; it is not a guest return code.

- `GetEventResult` / `SyncSaveDataMemory`: H 8055–8056 and 19566–19569 did not resolve the poll; H 1492–1493 linked Sync at boot but does not show a positive operation; the alternate library route at 19606–19609 did not bind. K 233–240, 255–258, 299–300, 1111–1161 and S 74–80, 167–213, 1573–1609 agree on the default event kind, slot-0 directory label, fixed bytes and empty poll. A null filter only is the safe compatible subset. Filter precedence, non-default flags, nonzero-slot event naming, capacity and delivery timing remain open.
- `Mount3`, `Umount2`: H 8093–8096 or 19582–19585/19618–19621 did not bind. K/S expose typed prefixes, but mount flags, quota, ownership and publication remain open. Classic `Mount`, `Mount2`, `Mount5`, `Umount`, `IsMounted`, and `TransferringMount` variants are not interchangeable.
- `GetMountInfo`: H 8063–8072 confirms a pre-init refusal `0x809f0001`, not successful blocks/free fields. `GetParam`, `SetParam`, `SaveIcon`, `SaveIconByPath`, `LoadIcon` depend on an unsettled mount contract and the two sources disagree on some implementation details or stub the call.
- `DirNameSearch`: public gt14:2826 is a nonbind; empty local queries remain supported. `RELIFT_ORBIS_ASSUME=sceSaveDataDirNameSearch` also permits names-only current-title listings without filter, key 0, either order. K 49–86,557–648 and S 698–785,1098–1130 agree on counts, clipping and order for lowercase ASCII letters, digits and hyphen. Relift requires 1–31 such bytes and a well-formed `sce_sys/param.bin` (K 362–385), zero-fills name tails, and refuses an unrecognized entry or more than 128 slots rather than reporting a partial view. This is a read-only local convention, not a new save format migration. `DirNameSearch2`, `DirNameSearchPs4`, other populated queries, wildcard precedence/order, and metadata arrays remain open.
- `CreateTransactionResource`, `DeleteTransactionResource`, `Prepare`, `Commit`: H 19546–19561 and 19586–19589 did not bind. K/S agree on signatures/prefix, not ownership, lifetime, atomic publication, or backup scheduling. K 959–991 does not transact.
- `Backup`, `Delete`, `Delete5`: typed compatibility sources disagree on host behavior and persistence; no successful PS5 observation established. `GetEventInfo`, `SetEventInfo`, `RegisterEventCallback`, `UnregisterEventCallback`, `GetAllSize`, `GetSaveDataCount`, `GetMountedSaveDataCount`, `GetProgress`, `ClearProgress`, `Abort` are not settled by the two PS5 sources.
- `Initialize`, `Initialize2`, `Terminate`: do not extrapolate from the measured `Initialize3` or the exact existing pre-init behavior. H 19610–19613 did not bind `Terminate`. Legacy `SetupSaveDataMemory`, `GetSaveDataMemory`, `SetSaveDataMemory` are separate entry points, not proved by the Memory2 records.

- `sceKernelMtypeprotect`: the exact local opt-in infers physical page type 11 and effective protection `0x13` for requests `(11, 0x12)` within one ordinary direct view, including the whole view. Address and length must be 64 KiB aligned, length at least 16 MiB and below 32 MiB. Verify transitions from other types, persistence across aliases, and protection at each neighbor on hardware. GPU-only and AMM views remain excluded.
- `sceKernelMapDirectMemory2`: measure a 64 KiB fixed GPU-only view inside a reservation, with type 12 and zero alignment on the stack. Query both the view and a second alias of the same physical offset before and after unmap. KytyPS5 569ec04d `src/kernel/memory.cpp:3091–3106` and AnyPS5 cd120ec5 `core/libs/prx/libkernel/DirectMemory/Export.cpp:522–531` agree on argument order and setting the view type. They are not console measurements. Relift requires nonzero 64 KiB-aligned addresses and offsets in an existing allocation, preserves other aliases, and stops for other shapes and unverified failures. The authored import regression verifies the named refusal and the seventh argument in the stop report for a nonzero alignment; it does not establish console behavior for that case.

#### AGC draw and scanout semantics (large; synthetic coverage, console parity unverified)

- `sceVideoOutGetFlipStatus`: [PS5 hardware](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261014-004800.log#L6386-L6394) advances offsets 8 and 16 by 250250 microseconds and 399474064 ticks (250249.96 microseconds at line 7704's TSC frequency). The shared [PS4 layout](runtime/hosts/ps4/sdk/include/orbis/VideoOut.h) names offset 32 submitTsc; it precedes the completion TSC in both samples. Relift samples the guest elapsed clock, not PS5 CPU usage, and associates enqueue time with the completed flip. Verify exact latch points, pending-only status, and offset 40.
- `sceVideoOutGetOutputStatus`: lines 8377–8386 show unregistered output only. Capture a guarded RGBA set before and after presentation before allowing a registered query.
- `sceVideoOutAddVblankEvent`: line 6500 reports 0x80290001, not a delivered event. Verify a working registration, identifier and payload without a flip.
- `sceVideoOutUnregisterBuffers`: lines 7877–7880 cover invalid handle, unused, negative and active set errors, not idle success. Measure unregister and re-registration of idle set zero before releasing VM ownership.

- Two-center arithmetic with scalar loads requires Wave64, matching enabled and addressed center inputs, both parameters linked to vertex outputs, waited scalar values and one packed FP16 target. It does not accept images or branches. Mixed flat and center arithmetic needs distinct, densely linked attributes. Declaring more inputs does not supply missing channels or prove helper coordinates for a texture sample.

- Ordinary pixel branches need defined inputs on every incoming path. The position XY check without interpolation does not supply Z, W or sample inputs. Multiple targets need matching formats, masks and a complete export sequence. Direct discard with multiple targets still refuses image operations without a snapshot.

- Discard snapshots stop above 1,024 scalar words or 128 image sites. Repeated uses of the same resource can occupy separate slots. A draw can still exceed the device’s descriptor, storage range or per-stage resource limits.

- A discard snapshot cannot reuse an image slot just because another branch mentions the same registers. Relift checks that the image and sampler reach the use under matching guards. Relift refuses a branch with no scalar loads if its body overwrites a loaded scalar needed by the snapshot. A pending value or a later conditional fetch does not prove that both paths supply the same binding. The first uniform `VCCZ` LOD query is a separate case, not permission to add an implicit sample to that arm.

- Discard snapshots refuse `IMAGE_SAMPLE_LZ` on 2D arrays and 3D textures. Decoding the coordinates does not bind the view or prove its layer. `IMAGE_GET_LOD` cannot share the direct binding with `IMAGE_LOAD` or an array or volume sample. Host LOD results do not establish bit-exact console derivatives.

- Discard depth comparisons with `IMAGE_SAMPLE_C_LZ` require a linear, single-level D32 view. A snapshot identifies depth per slot. The direct path refuses a mix with other image operations. An explicit-gradient sample needs all coordinates and gradients defined for the lanes that use them; a partial wait alone does not make a pending result available.

- The pixel store path with a null export refuses divergent image reads mixed with writes. It requires an unindexed draw and a separate linear RGBA8 image. Its terminal store guard does not establish which helpers may write, whether views overlap or which write wins. The NGG forward path also refuses guest-visible stores and atomics. A valid descriptor alone does not prove that each guest write runs exactly once, especially with repeated indices.

- At an NGG branch join, matching register names do not prove that every incoming lane has a defined value. Relift still refuses unproved register effects, missing waits and guarded descriptor reads that it cannot reproduce at draw time.

- Indexed sampler `V_SUB_F32` needs two ready FP32 vector sources and plain VOP2 or unmodified VOP3. It cannot overwrite a pending sample. Check exact subtraction pixels with live center interpolation on a device with fragment barycentrics.
- PS5 single-image indexed sampler `V_MAD_F32` accepts three ready FP32 VGPRs and plain VOP3 with optional DX10 clamp. Scalar, literal, packed, unfinished or pending sources, pending destinations, ABS, NEG, OP_SEL, OMOD and paired-image MAD remain refused. Check `indexed_sampler_mad_ready_sources` and draw the emitted catalog on a device with fragment barycentrics.

- Graphics shader selection refuses two matching catalog entries. A source address cannot resolve different shader code or vertex outputs for the same draw state. Pipeline caching skips combined vertex and pixel programs above 1 MiB and compute programs above 16 MiB. The cache limits do not bound driver memory or work in flight.

- Prefetched straight-line `S_LOAD_DWORDX8` image tables with shifted buffer samplers use the existing wave64 center snapshot proof: dense parameters, at most 128 scalar words and four samples. Center-only snapshots use one packed RGBA target. Snapshot `V_RCP_F32` uses the measured gfx1036/gfx1150 reciprocal table in MODE 0xc0 with IEEE disabled, not native division. Console mantissa parity is unverified. Shifted tables may mix plain and buffered X8 loads. With a prefetched plain X8 table, window XY supports five or six packed targets and compact window Z supports a packed target followed by R32. These paths require consecutive checked exports, matching position enables and explicit `DB_SHADER_CONTROL` of zero or `0x10` (early then late Z), with no depth/stencil operations, kill or mask export. Plain scalar moves may read a ready user register or an immediate; half interpolation and SDWA comparisons still need separate proofs. Split descriptor sources and conditional reads need independent proofs. Console parity of descriptor resolution and implicit derivatives remains unverified.

- Guarded center texture draws require matching `SPI_PS_INPUT_ENA` and `ADDR`. Confirm half-pixel XY (`0x302`) and compact window Z in v2 (`0x402`) on console for both guard outcomes. Partial enables, shifted center slots and coarse shading are not covered. Filled XY uses the ordinary symmetric D32 offset (zero clamp), inert without depth testing. Confirm on console whether POS_Z sees biased depth; nonzero bias with POS_Z and position wireframe remain refused.

- Exact discard `IMAGE_SAMPLE_B` reads FP32 bias before normalized 2D U,V (RDNA 2 ISA §8.2.5). Require whole-quad execution outside conditional regions, defined helper operands and the existing descriptor and wait checks. Opcode 165 still requires the measured mask and address combinations below. PS5 derivative precision and behavior with masked coordinate writes are unverified.

- Exact discard `IMAGE_SAMPLE_L` uses the trailing FP32 level after normalized 2D U,V (RDNA 2 ISA §8.2.4, table 43), with contiguous or NSA1 addresses and immediate completion wait. Other dimensions, packed levels, modifiers and unresolved sampler descriptors remain unsupported. Confirm fractional mip selection and special values on PS5.

- Pixel MIMG opcode 165 is inferred from gfx1036, not measured on PS5. Unmodified 2D FP32 forms matched `IMAGE_SAMPLE_B` in paired compute and pixel probes. Contiguous operands are bias, U, V; NSA 1 reads bias at VADDR and U, V from the low two extension bytes. Only the measured channel masks (NSA 0: 1, 3, 7, 10, 15; NSA 1: 1, 7, 8, 15) and a proven whole-quad pixel path are admitted. The additional masks (3 contiguous, 8 and 15 NSA) matched in wave32 compute probes against opcode 37 with tagged mips, signed bias and destination guards. The Vulkan sample uses implicit UV derivatives and a shader bias. Existing Orbis sampler descriptor limits still apply, including the refusal for a nonzero descriptor LOD bias. Other flags, dimensions, anisotropy and special-value/LOD precision parity remain unverified.

- Tiled depth/stencil: Mesa `d31140da` `src/amd/registers/gfx103.json:12592–12593` identifies `DB_DEPTH_VIEW` bits 24 and 25 as `Z_READ_ONLY` and `STENCIL_READ_ONLY`. For slice zero the existing Z_X paths accept each bit only when the corresponding aspect cannot write, with S8 enabled for the stencil bit. Conflicting write enables, tiled slices and different bases for a writable aspect still stop. Measure both faces against separately tagged depth and stencil planes, including a conflicting-write control, before claiming console parity.

- PS5 depth-only `MRTZ` uses a final uncompressed 32_R export, late tests, writable D32 and a unit depth viewport. Only written `DB_SHADER_CONTROL` 0x1 or 0x41 (exact discard) matches `DepthReplacing` without `EarlyFragmentTests`. Require matching ENA/ADDR 0x302 or 0x702. The latter places window Z at v4; confirm on console. Only waited scalar snapshots, defined whole-quad broadcasts and lane-local masks are projected. Wave64 overlapping SDWA GT masks and unproved ANCILLARY reads remain refused. Clamped absolute MAC requires only ABS on SRC0, no scaling, flushed mode 0xc0, IEEE disabled and DX10_CLAMP enabled. Unproved mixed flat and perspective launches still stop. Outside the sampled path, mixed color/depth remains unsupported. Stencil, coverage exports, depth bias, early or conservative depth and unproved output ranges remain unsupported. Test with alternating passing and failing depths, untouched padding and an unchanged color sentinel. `V_FRACT_F32` alone does not establish a bounded output: NaNs can survive. The plain instruction's 32-input flush and preserve controls agree on gfx1036 and STRIX1, not a console measurement.

- Relift accepts `V_FRACT_F32` only in pixel shaders, with plain VOP1 or unmodified VOP3, round-to-nearest-even and matching input and output denormal modes.
- PS5 fused FP32 operations need a host that executes `GLSL.std.450 Fma` fused. `NoContraction` on its result kept RADV gfx1036 fused with and without a shared multiply (2,048 wave32 MODE 0xc0, IEEE-off inputs matched the native instruction in both flush paths). [Vulkan does not guarantee fusion for this instruction](https://github.com/KhronosGroup/Vulkan-Docs/blob/main/proposals/VK_KHR_shader_fma.adoc). Other drivers, NaN payloads and console parity remain unverified.



- Pixel MIMG opcode 160, DIM 5, NSA 0, clear modifiers: treating it as `IMAGE_SAMPLE` is an inference for PS5, not a console measurement. On gfx1036, 120 paired wave32 dispatches matched opcode 32 for all 15 nonzero channel masks. A 4 x 4 texture tagged each component, texel, mip and array layer. Varying the layer, the minimum LOD, the quad coordinate slopes and the following registers distinguished implicit LOD from a fixed mip, a load and an explicit trailing LOD. Confirm on PS5 with the same tags, recording the packed results and untouched destination registers. The draw path still requires a supported array view.

- Pixel MIMG opcode 160, DIM 5, NSA 1, FP32 and clear modifiers: gfx1036 matched `IMAGE_SAMPLE` for DMASK 3, 6, 7, 8 and 10 in 40 paired wave32 dispatches. Another 24 pairs for DMASK 1, 2 and 4 returned only R, G or B respectively and preserved the next three registers. Independent Y and array-layer registers selected tagged texels and mips; the result packed selected channels in ascending order and left the other destinations unchanged. This is a PS5 inference, not a console measurement. Only the proven whole-quad point path with a supported layered view is covered; other masks and modifier combinations need separate evidence.

- Pixel MIMG opcode 160, DIM 5, NSA 1, A16 set, D16 clear, DMASK 7: eight gfx1036 wave32 probes matched opcode 32 with packed UV and the layer in the low half of the VGPR named by the first extension byte. Only whole-quad point sampling with a proved packed layer and a supported layered view is covered. This is inferred for PS5; confirm layer rounding at ties, nonfinite values and other masks on console.

- Pixel MIMG opcode 160, DIM 5, A16 set, D16 clear, DMASK 3: on gfx1036, eight wave32 pairs each for NSA 0 and NSA 1 matched `IMAGE_SAMPLE` (32) across tagged texels, layers and mips. U and V share VADDR; the layer occupies the low half of VADDR + 1 for NSA 0 or VADDRA for NSA 1. The probes returned R and G and left the next two registers untouched. This is a PS5 inference, limited to the whole-quad point path with a proved packed layer and a layered view. Confirm on console before extending to other masks or modifiers.

- Pixel MIMG opcode 160, DIM 1, NSA 0, A16 set, D16 clear: this is an inference from gfx1036, not a PS5 measurement. Documented LOAD, LOAD_MIP and SAMPLE_L controls preceded 120 pairs with opcode 32. Distinct FP32 channel, texel and mip tags plus untouched destination sentinels matched for all nonzero masks. `V_CVT_PKRTZ_F16_F32` put U in the low half and V in the high half of one VGPR; changing the following VGPR had no effect. Only the proven point-coordinate path consumes this form. Repeat the tests in an authored PS5 pixel shader before claiming console parity.

- Rectangle list: `VGT_PRIMITIVE_TYPE=7` with `VGT_GS_OUT_PRIM_TYPE=3` on AMD PHOENIX (GFX11.0.1), not a PS5 measurement. On a 32×32 viewport, the six permutations of three corners preserved the triangle's winding under back-face culling, unlike 17/3. Across axis-aligned, pixel-center tie and clipped cases with equal and unequal positive W, the missing corner follows the plane through the three inputs in screen space: add the two neighbors and subtract the right angle for each of Z/W, 1/W and PARAM0/W. The AOT geometry stage emits one strip, not two separately shaded draws. `pm4_gfx10_rectangle_pixels` checks exact coverage and single hits, including the diagonal, with a 1e-5 absolute channel tolerance. Only filled AUTO triples with lane-independent NGG, perspective-center PARAM0 and host geometry stores are admitted. Shared-axis products can differ by one float step. Indexed, skewed, degenerate, nonpositive W and other interpolation modes need separate evidence. Confirm on console before claiming parity.

- NGG loaded loops: `cfg::progress::loaded` proves disjoint unsigned pretests with one unit increment, not vertex independence or draw admission. Forward SCC, VCC and EXEC branches and jumps may split the body only if every path reaches the same increment and latch. The bound does not prove which lanes or values are live at the join. Charge both arms. Straight Wave64 saved-EXEC partitions subtract the first active key group from the saved mask before EXECNZ; charge at most 64 visits. These still stop before emission for lane independence, waits, repeated reads and fixed-cost draw binding. Nested loops, additional exits and branches bypassing the increment remain unproved. `graphics/loop_work.rs` maps waited V# reads from entry s8:9 or s10:11 (distinct user pairs even at identical offsets) to word zero of full version-2 kind-2 slots. A full LGKM wait as the first header instruction also proves the bound ready before the compare. Bounds between disjoint loops require the same unique waited descriptor on every incoming path, including prior back edges. A single waited X4, X8 or X16 root load can supply an aligned descriptor quad. The loop bound snapshot covers only that quad and its checked 64-byte constant slot, not the rest of a wide load. Other roots, dynamic offsets, partial quads and ambiguous bindings stop. GFX10 scalar packs, unsigned min/max, high multiply, bit reversal and `V_ADD_CO_CI_U32` carry outputs (implicit VCC, SDWA-selected or explicit VOP3) invalidate only overlapping snapshot words when their destinations are proved. This does not prove their execution in a lowered loop. `draw.c` charges up to 2^26 node-lanes per triangle-list draw (one full wave64 per index occurrence and per primitive, times instances). No loop is emitted. Lowering must use `Work::appendix_word` for each original scalar load, attach the matching record, verify repeated reads, launch and lane independence, and compare positions and parameters at the budget boundary. Check `ngg_loaded_loops` and `orbis_graphics_ngg_loop_work`.
- `AgcFilledNgg` strip constants: vertex table version 5 proves two full scalar reads and one four-word load through a waited pointer. A four-word destination that overlaps the packed descriptors can move only to free aligned registers with proved readers. The strip multiply proof covers plain VOP2 `V_MUL_F32`, not literals, SDWA, DPP or VOP3. Only filled four-vertex AUTO strips with first provoking are enabled. Other widths, indexed draws and different launch shapes still need separate proofs. Compare the `orbis_graphics_strip_constant_width` page-end read and `ngg_strip_pointer_width_follows_scalar_load` against a console capture before removing the opt-in.
- Packed pixel interpolation uses `V_INTERP_P1LL_F16` and `V_INTERP_P2_F16` on buffered and post-discard perspective-center routes with FLOAT_MODE 192, IEEE clear and DX10_CLAMP set. On RADV RAPHAEL_MENDOCINO (gfx1036), half deltas rounded nearest even, P1 fused to FP32 and P2 fused directly to FP16 matched all 31 finite 16×16 trials, including subnormal outputs. Rounding P2 through FP32 missed 14 pixels; splitting the multiply missed 12. This is RDNA 2 graphics evidence, not a PS5 measurement. Overflow to signed infinity, infinities and NaN propagation through half arithmetic and host FMA are unmeasured. Require dense NGG triangles, exported channels and matching packed halves in `SPI_PS_INPUT_CNTL`. P1LV, source modifiers, mixed-width parameters at one location and other primitive orders remain unsupported.
- Post-discard interpolation requires an intact primitive mask, saved coverage, a null SCC0 exit and immediate whole-quad expansion from that live saved mask. Conditional pairs, stale I/J and a first partial write to raw ANCILLARY remain refused. Each phase may overwrite a coordinate only after its last use. A whole-quad P0 write to I or J ends that coordinate’s lifetime; a later phase needing it is refused even if another move wrote it again.
- Packed discard PARAM2–7 must be separate from FP32, with all declared channels linked. Flat P0 is limited to VSRC 2, a disjoint extra location when packed inputs are present, and the same re-expanded whole quads after a kill; the draw path requires NGG triangles and a keyed clamp.
- RDNA 2 ISA §10.4.2, Table 53: `V_INTERP_MOV_F32` selector 2 loads P0 from the primitive selected by M0's per-quad mask and LDS base. The flat input uses the draw's provoking vertex, not a surviving fragment. `S_WQM_B64` (opcode 10) enables all four lanes of each surviving quad, so helpers read that same P0. Dormant lanes treat vector instructions as NOPs (ISA, vector execution); fully rejected quads cannot rejoin the shrinking coverage mask. Without re-expansion or across a split, the proof does not apply.
- A discard snapshot may drop an unfinished perspective P1 only when an ordinary scalar-source `V_MOV_B32` replaces the whole destination before any branch, in the same whole-quad region. The partial cannot be read or alias ANCILLARY. A later P2 needs a new matching P1. A VCCZ bypass containing flat interpolation or LOG/EXP alternatives is not a uniform LOD query; crossing paths and unproved wave predicates still stop. On llvmpipe the draw with unused center coordinates matched exactly. The shader that uses a fresh P1/P2 pair compiled to the same SPIR-V as the version without the dead P1. Its pixels remain unverified because llvmpipe lacked `VK_KHR_fragment_shader_barycentric`. Repeat the draw on a device that supports it.
- In discard snapshots, `S_CSELECT_B64` and `S_ANDN2_B64` can precede a scalar wait only if both source pairs and the destination pair are disjoint from pending loads. Selection still requires a defined, uniform SCC on every incoming path.
- Discard projection of `V_SUB_F32` SDWA requires full DWORD sources and destination, no modifiers and defined, ready scalar words or inline constants. Only the keyed output clamp form with a ready, uniform VCC_LO data source and a VGPR right operand can use a destination modifier. Partial selects and live mask aliases stay unsupported.
- Discard snapshots (FLOAT_MODE 192, IEEE clear) use the keyed DX10_CLAMP DWORD SDWA `V_ADD_F32`, `V_MAX_F32` and `V_MUL_F32` lowering, with NEG1 only on multiply. No partial selects, DST_U, OMOD or other source modifiers. Inputs must be defined VGPRs, ready uniform ordinary words or inline constants. ADD also permits ready VCC_LO data at SRC0 opposite a VGPR. DWORD `V_CNDMASK_B32` accepts two VGPRs, ABS1 or NEG0 alone and a reaching VCC mask, not scalar data.
- Wave64 discard can reuse VCC as data after `S_AND_B32` (low) or `S_ADD_I32` (either word) of a uniform ordinary word and an inline integer. `S_PACK_LL_B32_B16` writes low from ready high and low or low and an ordinary word, preserving SCC. A data write invalidates the mask; a comparison invalidates the data. Pending or missing halves cannot be packed.
- Discard `V_FMA_MIX_F32` reuses the checked pixel lowering with two VGPR multiplicands, no clamp and only these (SEL, half, ABS, NEG) combinations: (0,3,0,4), (0/2,2,0,4) with inline addend; (0/3,3,0,0), (2,2,7,0), (0,2,3,0) with VGPR addend. The discard proof requires all input words defined, even for a half read.
- `V_RCP_F32` in discard snapshots uses only a defined VGPR in plain VOP1, FLOAT_MODE 192 and IEEE clear. It reuses the private reciprocal correction table checked on gfx1036 and gfx1150; equality on console silicon is unmeasured. No scalar source, literal, SDWA, IFLAG or other transcendental operation is enabled by that rule.
- Wave64 discard snapshots can use plain VOP1 `V_RSQ_F32` from a ready VGPR at FLOAT_MODE 192 with IEEE clear. Only programs with RSQ select the existing extended pixel math table (ABI 2, set 1 binding 2); snapshot data remains at 7 and images skip that binding. No scalar, literal, SDWA, VOP3 or wave32 RSQ.
- Proven VCC_HI data survives a one-word snapshot load or uniform move to VCC_LO. Neither proves the high word. A two-word load, comparison, or missing definition on a reaching path still blocks a later high/low pack.
- A pending scalar load may cross a saved-coverage SCC0 only at a root terminal null exit immediately after a ready `S_ANDN2_B64`, with no outstanding joins. The survivor path still owes a wait.
- The opt-in FAST geometry pin binds one complete pre-relocation AGC v24 record and both conditional compiler variants in memory only. It is not a live creation, user mapping, wave-start witness, pixel pairing or draw. Other register layouts, overlapping tables, headers over 64 KiB and payloads over 1 MiB are refused.
- A packed P2 needs a live P1LL matching attribute, channel and source half. An unwritten destination half cannot be read or exported before completion. A mask change or branch ends the post-exit pairing proof.
- FAST Wave64 catalog v1 contains only plain two-export, 901-word, single-window modules. Linked or range-table variants are refused, not serialized as v1. RESINFO owns worker bit 10; arithmetic owns bit 11. No draw or live access permission follows from conditional emission.
- FAST factor-one private store logs are conditional compiler output only: one forward indexed raw XYZ site, no catalog or draw authorization. Guest writes require actual descriptor and physical disjointness proofs, ordered whole-draw ownership, a single nonreplayable buffer-plus-color commit and synchronized CPU visibility.
- The detached FAST singleton matcher accepts sealed authored evidence only. No live loader binds the executed program to the compiler pair, proves user placement, group and wave membership or supplies the required starting lanes and flags. Entry layouts 1–4 describe requirements, not permission to fetch, dispatch or draw.
- FAST stage-2 relocation (`rl_fast_relocation`) checks sealed v24 original and relocated headers, both register writers and both complete code snapshots only. It has no live producer: require independent unique generation, last-writer history, full compiler header and continuous exclusion through retirement. Inline, fused, unowned and ambiguous creations remain unsupported. No draw enabled.
- FAST writer history is opt-in for sealed authored streams only. Ordinary and shared locked notices invalidate same-VA creations and watched command spans, not physical aliases, remaps, escaped pointers, lifted stores or deferred mutations outside those paths. No live capture, read or draw authority.
- Conditional FAST GLOBAL dword loads require 64-bit global mode and one complete aligned span per active lane in an owner-granted immutable window or v2 range. No inference of grants from shader pointers. Refuse cache flags, LDS, special scalar pairs and non-dword forms. Sticky ALIGN/WRAP/DENIED stop publication, not guest trap emulation; live ownership, placement and dispatch remain open.
- Opt-in Wave64 math: only the joined FAST body proves compact and checked SDWA DWORD `V_CVT_F16_F32` and `V_MAX_F16` upper bytes dead before any observable read, including through copies. Live or unknown sibling uses still stop, including MIXLO source selectors that read the high half. Ordinary graphs still exclude loops and compressed exports; unclamped MIXLO/HI require a one-shot written-half NaN guard (sticky FAST bit 11); never publish a faulted group. Payloads remain unmeasured. Only keyed DX10 saturation hides those payloads. Check both EXEC halves, inactive sentinels and direct half ties in `tests/lower/wave_half.rs`. No geometry shader starts translating from this alone.
- FAST Wave64 SDWA: scalar FP16 expansion selects a word of a ready scalar register; ABS narrowing preserves the other half. Dual-scalar FP32 MAX/SUB and dual-scalar clamped FP16 MAX require unscaled DWORD controls. No inference of additional user registers, pending VM results or indexed-lane values. `BUFFER_LOAD_USHORT` requires a naturally aligned in-bounds half and authority for the entire containing dword; partial grants still fault.
- FAST Wave64 `V_FMA_F16` demand uses OP_SEL for each plain VOP3 source, including aliases. A selected high half remains live; no assumption about the prior write or an unselected destination is made.
- FAST Wave64 compact high-word tracking ignores only the shifted-out upper bytes of SRC0 at plain `V_LSHL_OR_B32` with inline count 16. SRC2 aliases still consume every byte. Other counts, dynamic shifts and any later high-word read still stop.
- FAST Wave64 SDWA FP16 PRESERVE (RDNA 2 Table 88): clamped MAX of an inline integer low word and VGPR high writes either word; SUB of two VGPR low words writes high. Both require the old destination, mode c0, IEEE off, DX10 on and no input modifiers or scaling. Active SUB NaNs fault the group before publication (bit 11); no payload or compact/DWORD high value is assumed. No console readback or geometry launch follows.
- FAST Wave64 `IMAGE_LOAD`, `IMAGE_SAMPLE_LZ` and `IMAGE_GET_RESINFO` check compact siblings against actual address words, including NSA aliases. A16 odd tails use only the low half; this is not permission to emit A16. Live high components, full-width MIX operands and unknown upper bytes still stop. No compact high-bit value or live draw is assumed.
- Buffered `V_FMA_MIX_F32` supports two VGPR multiplicands (one or both half), a full VGPR or inline addend, and the checked unclamped selector and sign forms only. RADV gfx1036 graphics showed one fused nearest-even result, preserved half subnormals, signed FP32 flush before rounding, and the first modified NaN payload without quieting; invalid products outranked a NaN addend. These are RDNA 2 observations, not PS5 measurements. Check the exceptional cases on PS5 before claiming parity. Other modifier combinations, scalar registers, literals, half addends and MIXLO/MIXHI remain unsupported.
- Buffered wave64 pixel vector arithmetic can read `VCC_HI` as data only while its own scalar word is defined. A compare invalidates both data words, and a new scalar load needs `lgkmcnt(0)` even if it replaces only the high word. Mask bits, saved EXEC and writes to the low word do not define high data. The same word proof applies to buffered VOP2, including the MAC multiplier, not to scalar pairs. Check `shifted_waited_vcc_high` and `shifted_mac_vcc_high`; buffered `S_ADD_I32` still requires a uniform source pair and a destination below VCC. Saved EXEC or pending overwrites and `V_MED3_F32` remain separate checks.
- Four-vertex NGG strips with first-vertex provoking and proved center arithmetic or the two-parameter inline sampler are partial. Each `V_INTERP_P1_F32` result is private until its matching `V_INTERP_P2_F32`. KHR barycentrics and per-vertex inputs rotate together, preserving the real-valued expression but not necessarily FP32 rounding. On RADV RAPHAEL_MENDOCINO (gfx1036, Mesa 26.2.6-arch1.1), comparing two ordered FMAs with AMD explicit vertex parameters against KHR on eight 32×32 strip orientations with unequal W gave 5,372 differing components out of 32,768. The maximum absolute difference was 9.5367431640625e-7. This is not a PS5 measurement or a general error bound; later branches and sampling can amplify differences. The runtime reports this path once. Other uses of raw parameters remain unsupported on these strips.
- NGG FAST input: `pm4_fast_launch_frozen_input` exercises a direct AUTO point-list snapshot with explicit Wave64, E=P=J=1 and separate 128 vertex and primitive limits. No draw uses it. Require a matching live program, actual wave and v5 mapping, frozen linked resources, one M0 allocation, exact exports and pixel linkage before emission. Never replay FAST as ordinary vertex state.
- `UnitGroupDraw` is an authored PM4 input snapshot only: one AUTO triangle, one Wave64, no reuse, POS0 and separate 3-vertex/1-primitive declarations and reservations. No console mapping inferred. Require keyed bounds, a unit pin and verified start values, ownership, actual ordered output and a matched pixel stage before a private draw.
- The separate linked unit v1 fixture consumes one flat PARAM0 (x or xyzw) on one ordered Wave64 triangle, with an immutable original PS, exact controls and private RGBA8 readback only. `RL_FAST_UNIT_SEPARATE_OBSERVATIONS` stays open. No runtime smooth, default, clip, other masks, store, multi-input, multi-group, guest draw or publication authority.
- FAST `unit::unitparam::FlatPin` is an opt-in compiler fixture for one exact flat PARAM0 and a pinned ordinary PS. Require a separately matched linked launch, ordered first-provoking list, effective controls, checked record and private resource leases before runtime use. Smooth, default, clip, multiple inputs and guest admission stay closed.
- The single-walk POS0 fixture guards setup through one prepared AUTO but retains `RL_FAST_UNIT_UNOBSERVED_WRITES`: exclude direct CPU, alias, locked and deferred writers, mapping changes in flight and evidence mutation through retirement before live use. No player selection, resource permission or draw.
- The detached POS0 unit matcher compares a writer-tracked prefix and a separately prepared AUTO against one sealed pair and independent starts. `RL_FAST_UNIT_SEPARATE_OBSERVATIONS` stays open: live use needs one writer observation through the draw. No read grant, execution, ordered result, pixel link or publication follows from this match.
- The private unit raster fixture consumes one ordered POS0 triangle with a separately pinned no-input catalog PS and a tight seeded RGBA8 target. No PARAM, clip, images, guest publication or game draw. `RL_FAST_UNIT_SEPARATE_OBSERVATIONS` remains open; the authored topology and start values are not console evidence.

- FAST graph identity is conditional on an ordinary non-debug launch and immutable program. No live admission: issue, owner, launch, record and emitter proofs are separate; the existing one-triangle emitter still refuses sparse or trailing code.
- FAST Wave64 binding 0: 12–32 supplied physical users need entry v3 (single window) or v4 (ranges). The v1 catalog refuses wide entries. Host placement, actual values, launch, ownership, bindings and dispatch remain unproved. No draw enabled.
- FAST scalar entry: one excess word may be discharged on forward paths by identical integer compares with unchanged operands. For loops only reads before the first header may use this proof; later reads need independent all-path definitions and retirement. Loop roots and bounds, more than one excess word, and over 32 simultaneous predicate facts are not covered. Missing writes fault before the guarded read. Physical user placement and live dispatch remain unproved.
- FAST private compute (`fast_run.c`): sealed authored matches only, GPU-read-only power-of-two spans of 4–64 bytes, no images. Live exclusion, exact membership, reachable-range authority, allocation visibility, raster pairing and final publication still require independent proofs. A version match is not a lease.
- FAST private draw (`fast_draw.c`): authored POS0 and linked records only. Catalog PS reads no inputs or flat P0.x; multiple flat reads are native fixtures, not guest PS proof. First provoking, optional POS1.x or .xyzw clip, single-sample RGBA8 UNORM; no smooth, IDs, layers, depth or blending. No live wave-to-group or start-vector proof or owner lease. A private pixel result is not permission to write guest memory.
- FAST publication (`fast_publish.c`): isolated authored draws only. Requires a pre-witnessed warm linear PIX1 target, every exact input, stable modes and external exclusion through retirement. Real draws stop without independent wave-to-group mapping, start vectors and completion-scoped ownership; no retry or live fallback.
- FAST store owner: isolated single-group fixtures only, one sealed indexed XYZ site and one tight picture. Live draws still need an exact issue and resource proof, both fault fences, queue exclusion and synchronized visibility. No aliasing, repeated destination, multi-group order or replay is admitted.
- FAST Wave64 MUBUF: ordinary linear IDXEN/OFFEN combinations and SGPR, individual VCC word, proved M0, NULL or integer inline SOFFSET still require a checked immutable window at issue. Unretired producers, unsupplied words, EXEC offsets and stores remain refusals. Swizzle, ADD_TID, ambiguous stride/range policies, wrap, unsupported format and unproved enclosing spans remain faults. Do not infer descriptor fields from an instruction census.
- FAST Wave64 PARAM9..31: require publication v3, the complete extended link key, cleared scratch of the reported length, actual identity-linked PS controls and sufficient maxVertexOutputComponents / maxFragmentInputComponents before using the reader. No linked catalog v1 admission, packed/default interpolation, last-provoking mode or live draw synchronization is established here.
- FAST private draw budgets include Position, declared PARAM vec4s and ClipDistance. A 128-component vertex budget cannot carry 32 PARAMs even without clipping. Only the sealed single-target RGBA8 fixture is covered; live ownership, image-bearing compute and general pixel resources need independent admission.
- Opt-in Wave64 SDWA `V_MUL_F32` uses the gfx1036 c0 IEEE-off DX10-on rule: round the full product to 24 bits before signed flush, then scale and clamp. FAST keeps bit 11 for unclamped NaNs. Verify the threshold and modifier order separately on PS5. Default compute and pixel arithmetic still need a separate audit; no geometry shader starts translating from this alone.
- FAST modified SDWA `V_MUL_F32` accepts one uniform VCC dword with the usual entry and retirement proofs. Two scalar inputs, other special codes and VCC on the standalone wave-math route remain refused; require independent source legality, readiness and retirement before widening.
- FAST keyed links support clip-only POS1.x and POS1.xyzw when position format and output control match. Other masks, cull, misc and unlinked POS1 still need matching slot, reader and draw proofs. `FAST GLOBAL` needs checked per-lane address ranges, immutable grants and VM retirement before any read.
- FAST Wave64 operand readiness is conditional: require the reported register and physical lane inputs, including lane zero on a possibly empty READFIRSTLANE, and independent load retirement and visibility proofs. Intact EXEC copies and unchanged SCC guards can prove active-lane coverage. Widened exports still require actual inputs outside the written mask; indirect registers, cross-lane effects and hardware behavior beyond allocation remain unproved. No draw or translation is enabled.
- FAST Wave64 image loads are conditional. Bind a unique immutable descriptor and a matching resident, single-level RGBA8 view per used key. Reject null T#, aliases, excess keys and unproved layouts or lifetimes. No draw or shader translation is enabled.
- FAST image capacity: at most four live T#/S# keys per view class. Refuse excess keys, including a six-key class, before dispatch. Count actual bindings, not issue sites. The offline v1 catalog refuses image tables rather than discarding their key.
- FAST Wave64 `IMAGE_SAMPLE_LZ` is conditional on an exact, immutable T#/S# binding and defined normalized XY. Prove compute visibility, residency and the host filter mapping; no border, comparison, reduction, anisotropy or unnormalized path. Native filter rounding can differ. No draw or shader translation is enabled.
- Conditional FAST `IMAGE_SAMPLE_LZ` packs D16 results as complete half pairs only (two or four enabled channels, contiguous XY or NSA1), using the ordinary image emitter. A16 coordinates and odd D16 tails still stop; there is no proof for the unwritten upper half or for native filtering precision.
- FAST Wave64 arithmetic requires identical decoded and emitted register sets. DPP, relative banks, write-lane and unproved byte effects still stop the checks. Verify lane coverage and pending loads separately; no shader starts translating from this alone.
- Unit-amplification Wave64 geometry can compile conditionally without a guest barrier only with zero LDS, no DS or implicit LDS transfer, no stores and no back edges. No independent vertex proof or point-launch authorization follows. Match live group inputs, topology, slot limits, read grants and links; require fault-free completion before publication.
- FAST scalar register offsets require ready physical SGPR or VCC data at issue and a fully retained, aligned, authorized 48-bit span. Negative combined offsets, M0/EXEC/other special sources and loads crossing grant boundaries remain refused. Conditional emission supplies no live authorization.
- FAST Wave64 SDWA carry: Table 88 byte/word writes require the old VDST on preserve. Reserved destination controls and unproved carry CLMP/OMOD still refuse. Source reads remain conservative whole words; no inference about an unknown upper half, no new shader translation.
- NGG wave index: merged bits 24–27 stay symbolic. `S_CBRANCH_SCC1` may skip a single validated GS allocation request and its scalar packing. Divergent temporaries are unavailable after the join. For a single aligned LDS word, `ngg_lds_broadcast` proves that only lane zero of wave zero writes entry v5 and every Wave32 lane reads it after a common barrier and drains. The result is symbolic: require unique merged indices from zero, shared LDS capacity, a live writer input and its vertex mapping before using it. Other masks, aliases, incomplete drains, additional exchanges, cull predicates and repacked exports remain unproved. Never infer wave zero from EXEC alone.
- NGG LDS wave words: `ngg_wave_word_addresses` and `ngg_wave_word_drain` check explicit scalar words (including either VCC half) from intact merged s3[27:24] in plain moves and shift/add address calculations. Zero is conditional on a single Wave32. After the last DS only drain independence is proved, not the arithmetic result. Other VCC uses, arbitrary multi-wave strides, actual launch and repacked exports still need proof; no cull shader is emitted.
- NGG FAST `ngg_wave64_exports` checks physical POS0, PARAM and PRIM records only for witnessed Wave64 paths. Live wave/slot mapping, M0 and VGPR origins, cross-wave order, POS1 semantics, linkage and host publication remain unproved. Do not enable draws from this query.
- Detached `UnitPin` covers only the authored Wave64 POS0 profile, one group, three vertices and one primitive. Both keyed modules are requirements, not launch evidence. Match the independent offer, relocation, writers and all start values before considering a private run; no read grant, pixel link or publication.
- NGG FAST `ngg_wave64_clip_exports` additionally checks witnessed POS1.x or POS1.xyzw clip-only records. It cannot establish live controls, misc or cull outputs, producer values, host clipping or draw eligibility.
- Detached FAST reader/PS pairing is authored only: sealed one-point evidence, private ordered triangles, full linear RGBA8, no depth, clip limited to keyed POS1.x or POS1.xyzw with enabled ClipDistance and exact reader extent. Ordinary PS support stops beyond inline moves and flat P0.x; native smooth and wide interface fixtures are not guest barycentric translations. Live evidence, binding ownership, post-fence checks and target publication remain separate obligations.
- Detached UnitGroupDraw compute accepts only an isolated one-wave POS0 triangle, one authorized span and exact ordered output. Separate writer and prepared observations remain open; no live launch, pixel pairing, store, image or publication authority.
- Detached FAST pairing v2 requires one matching complete PS original, its independently derived ordinary body and a sealed row. Bounds: 1024 candidate pins, 4096 header bytes and 2048 payload words per pin. No live creation/relocation witness, immutable draw-time ownership or proof for general PS tail aliases; equal executable prefixes alone do not identify originals.
- The authored FAST reader snapshot stages nonempty v2 triangles without clip for ordinary isolated replay. The flat PARAM0 and user-register fixture does not establish live pairing, guest barycentrics, descriptor authority, zero-copy handoff or publication.
- The detached authored PS planner replays sealed ordinary inputs only. It rejects extended snapshots, producer-dependent interpolation beyond one flat channel, multi-target and depth draws, stores, raw windows and non-linear textures. Creation, geometry linkage and publication remain independent obligations.
- NGG LDS culling: the catalog checks the subgroup, index export, instance and LDS resource fields and retries a single triangle without entry EXEC or a lane-ordered v5. Non-unit `PRIM_AMP_FACTOR` (including 128) remains unproved: Mesa `d31140da`, `src/amd/vulkan/radv_shader_info.c:1363–1372`, uses 128 as a sizing target, not as the no-GS factor. A compatible header does not prove a live Wave32 AUTO triangle, disabled fast launch, group limits, offsets, the cull predicate or compacted exports. Check those against the same draw before emitting a variant; see `ngg_cull_launch_catalog` and `ngg_cull_launch_payload_precedence`.
- NGG full entry EXEC: `lower/ngg.rs` projects immediate and proven EXEC_LO moves only when the standard primitive and vertex masks follow and no new lane can communicate. Guarded LDS publication, saved-mask control, high-half observations and computed allocation or PRIM require wave and workgroup proofs. Check partial waves against exact register, LDS and export results before admitting them.
- PS5 NGG register-only conversion and inline MAD/FMA use FLOAT_MODE 0xc0, IEEE off, plain operands and a defined vertex input. Declared user words remain unavailable. The last position may be followed by arithmetic only before a parameter export. Live scalar inputs, partial writes without a prior definition, clip exports, writes to the instance input and projected predicates require separate proofs.
- In a plain NGG fetch table a retained VOP1 move needs an inline value or untouched launch input and must reach an enabled export. Dead copies, aliases of removed indices and pending fetch destinations remain unsupported. A fetch index still requires the proved conditional select, not a constant or an unconditional copy.
- NGG vertex launch: `VGT_SHADER_STAGES_EN=0x02002000` requests primitive generation and passthrough with `ES_STAGE_OFF`. Mesa `d31140da86c68e665afb20119f9248beab56c65b` (MIT), `src/amd/registers/gfx103.json:851–856,15066–15087`, `src/amd/vulkan/radv_cmd_buffer.c:4173–4214` and `src/gallium/drivers/radeonsi/gfx/si_state_shaders.cpp:1330–1348`, uses `ES_STAGE_REAL` for a vertex shader without tessellation or geometry (`0x02002010` after masking wave and group fields). AMD LLPC `40cb8d95ad8d6f7f1652e3fd47d39667594cce08` (MIT), `lgc/lowering/RegisterMetadataBuilder.cpp:1480–1489,1524–1539`, agrees. Neither establishes that OFF is equivalent on the console. The PS5 profile accepts the masked `0x02002000` launch only for a matched merged vertex passthrough. `sceAgcCreatePrimState` copies the stage pair from shader specials. A PS5 program supplied that value; a local replay with other state assumptions matched console footage in opening content and layout, not exact color. This is a compatibility inference, not an isolated console measurement. The authored wave64 indexed control compares both values against the same RGBA8 and fence expectations on host Vulkan. Console vertex IDs, primitive exports, facing and byte equality are unverified. Tessellation, GS enable and fast launch remain excluded.

- PS5 NGG raw vertex loads may use up to eight independently constructed SGPR quads. A partially supplied quad can be rebuilt if every user source still has its entry value when read. Each requires a masked 48-bit base, stride one, a byte count derived from user data and raw OOB control before its first use. The byte count may pass through a zero-extended scratch pair before a non-overflowing left shift; an unproved shift, clobber or source stops translation. Draw-time spans must overlap or touch; gaps, loaded or rewritten quads, mixed direct and constructed inputs, and other stride policies still need separate proofs.
- PS5 NGG single indexed matrices require a waited, indirect pointer and a 32- or 64-byte constant block. Both byte offsets must be static, four-byte aligned and below 1 MiB. Each read must fit one readable VM block below 2^48 and avoid draw attachments. Direct and buffer roots stay unsupported.
- PS5 NGG X8 descriptor snapshots require one user-rooted pair of V#s and a separate user-rooted X2 pointer, aligned constant offsets, waited scalar dependencies, one instance and FP32 flush mode. The high scalar X4 must fit a zero-stride byte buffer (OOB_SELECT 3); the low indexed dword must fit a stride (0 or 1) or use a zero-stride byte buffer (3). The VOP1 VGPR reciprocal and IFLAG value digests agree on gfx1036 and gfx1150, not a measurement of the PS5 GPU. Require mode 0xc0, IEEE off, no traps or exception enables, no flag observation, a uniform first-lane source and intact comparison masks. At most 17 user words leave 15 snapshot slots. Missing user words, overlapping attachments, empty, unreadable or wrapping spans, other policies, clip exports, partial waits, mixed raw and formatted loads, and repeated or partially overwritten descriptor chains remain unsupported.
- Ordered indexed NGG GLOBAL snapshots with a normalized RGBA8 attribute and zero stride accept 1–4,096 rows of 16 bytes, bounded by the stage proof of scale plus bias below 4,096. Strided snapshots retain the 1,024-row limit. The entire span must be readable, aligned, disjoint from render targets and fit with the vertex data in `maxStorageBufferRange`; out-of-range shader accesses fault before target publication.
- NGG GLOBAL row indices may depend on the original vertex or instance ID only for single-instance indexed draws with zero base vertex and first instance. Snapshot bounds use the largest drawn index and reject more than 1,024 rows. Other entry VGPRs, mixed row sources, unknown pointer roots and escaping table values remain unproved.
- NGG GLOBAL rows require an unmodified, waited, aligned SGPR pair from one S_LOAD_DWORDX2 through the original user pointer. Wide roots, nonzero vector load displacements, cache modifiers and loads other than GLOBAL_LOAD_DWORDX4 remain refused. A proven pointer does not establish packed scalar effects, table ordering or export legality.
- NGG GLOBAL attribute indices selected before a launch-register overwrite must remain live through their own packed fetch. A pending or clobbered index, a new selection after either launch input changed, unmatched table order and unsupported scalar moves still stop.
- Ordered PS5 NGG vertex tables accept a clear buffer `RESOURCE_LEVEL` bit as an inferred compatibility rule. The basis is one observed PS5 program's raw vertex table and two PS5 compatibility implementations: [KytyPS5 vertex fixture](https://github.com/KytyPS5/KytyPS5/blob/d3e325159e5ce6cdb580c6f6b360430489fd0cda/tests/ShaderRecompilerComputeTests.cpp#L21591-L21599) and [AnyPS5 formatted-load fixture](https://github.com/boykopovar/AnyPS5/blob/ae8714c0a2f021019b6cb93b16ddec3276c78984/core/libs/prx/libSceAgcDriver/tests/execution/BufferFormatOob2StrideZero.cpp#L22-L25). Neither fixture measures PS5 hardware. The [RDNA 2 ISA guide](https://docs.amd.com/v/u/en-US/rdna2-shader-instruction-set-architecture), section 8.1, requires the bit to be set. Keep direct descriptors strict. Compare equivalent authored vertex fetches on PS5 with only this bit changed before claiming console parity.

- PS5 unwritten VRS: `AgcInactiveHtile` assumes `DB_Z_INFO.TILE_SURFACE_ENABLE` cannot supply a rate when `DB_DEPTH_CONTROL` is zero and `DB_HTILE_SURFACE` is explicitly zero. Mesa `c2d46a57` `gfx103.json` defines the fields, not PS5 queue startup. Measure rate-sensitive pixels with tile enable toggled, HTILE surface unwritten versus zero and a prior nonzero rate. That startup assumption does not enable active depth HTILE.
- Active HTILE: single-sample D32 64KB_Z_X, level/slice and XOR zero, 8-pixel multiples, pipe aligned, full cache, no VRS or render overrides. Mesa `d31140da` `src/amd/common/ac_descriptors.h:215–338`, `gfx10addrlib.cpp:630–680,1294–1390`, `gfx10SwizzlePattern.h:5448,5952`, and PAL `c5e800072a32` `gfx9MaskRam.cpp:3320–3374,3429–3491` describe the 16-pipe Navi1x software model, not a PS5 capture. Only canonical full-range expanded or matching register 0/1 clear depth and neutral-pretest expanded/clear S8 (Z/S requires ZRANGE_PRECISION=1) are admitted. Changed clear tiles publish the whole affected aspect before changing its key; untouched and read-only data keep their representation. Compressed ZMASK/SMEM, narrowed ranges, partial edge tiles, non-endpoint clears, explicit DB decompression/clear draws, sampled HTILE and alternate patterns remain stops. Compare tagged 8×8 blocks across 1024×512 boundaries and before/after a scissored draw and release on console; no compression-ratio, cache, or timing claim.
- `AgcDisabledDepthHtile` additionally assumes an explicitly programmed but disabled depth/stencil unit cannot source a rate. Mesa `d31140da` `gfx103.json` defines the allowed compare fields, FULL_CACHE, DST_OUTSIDE_ZERO_TO_ONE and PIPE_ALIGNED. Require zero render control, no HTILE VRS encoding and a written surface. Verify the disabled compare/cache variants with rate-sensitive pixels before removing this opt-in.

- Unwritten single-sample state: Mesa at the same pin, `src/amd/common/ac_shadowed_regs.c:2151–2184,2509,2526,2541–2542,2613,2629,2831–2848`, clears the context slots for `DB_VRS_OVERRIDE_CNTL`, `PA_CL_VRS_CNTL`, `DB_RENDER_CONTROL`, `DB_EQAA`, `PA_SC_MODE_CNTL_0/1`, `DB_ALPHA_TO_MASK` and `PA_SC_AA_CONFIG` to zero. This does not clear UCONFIG `GE_VRS_RATE` (`src/amd/registers/registers-manually-defined.json:61–65,176–180`), or establish that a console submission starts after CLEAR_STATE. The measured AGC version 13 defaults (obSCEne `de5efc406319ade18df00654025494804405a7fb`, MIT OR Apache-2.0, `reports/hardware/report-20261013-172400.log:14562,14580,14593,14691,14727,14733`) give alpha-to-mask `0xaa00`, EQAA `0x10000`, render control and AA config zero, and mode controls `2` and `0x06020000`. Returning a table is not programming it. Only an explicit zero `VGT_DRAW_PAYLOAD_CNTL` establishes that an unwritten `GE_VRS_RATE` is disabled (Mesa `src/amd/vulkan/radv_cmd_buffer.c:4250–4263`).

  For each of the eight context registers capture the live value and written flag at the draw. A recorded write settles that submission only. For unwritten slots, read back console state on first use and after seeding a contrasting prior submission: vary the override and combiners for `DB_VRS_OVERRIDE_CNTL` and `PA_CL_VRS_CNTL`, MSAA and sample iteration for `PA_SC_MODE_CNTL_0/1`, counts for `PA_SC_AA_CONFIG` and `DB_EQAA`, and render and alpha-to-coverage enables for `DB_RENDER_CONTROL` and `DB_ALPHA_TO_MASK`. Distinguish inherited values from resets before changing any guard.

- Different AGC exports: project-oops/obSCEne `1f74fc6d` (MIT OR Apache-2.0), `include/obscene/platform.h:1732–1751`, measured `sceAgcGetFusedShaderSize` `nQT5kYLv0cg`, `sceAgcFuseShaderHalves` `nApJjpKNBl4` and `sceAgcCreateInterpolantMapping` `pdEV7bI6COI`. Those results do not establish the contracts of Relift’s `_0080` `dolOmWH+huQ`, `_0200` `fd5Bp5tGTgo` and `_10000` `dbOlWdppb4o`, respectively.

- `sceAgcGetRegisterDefaults2` and `sceAgcGetRegisterDefaults2Internal` (console measured by a third party, project-oops/obSCEne `de5efc40`, MIT OR Apache-2.0): `src/probe/sections/agc.c:26454–26716`, report-producing `1f74fc6d:26481–26743`, `reports/hardware/report-20261013-172400.log:14484,15477,16374,17306,17507,17699` and their record walks. Versions 13, 12 and 8 have distinct tables. The public viewport capture stops at 1024 of 1280 bytes and the last internal entry at 16 of 24 bytes for each version; both tails remain guarded. Getter contents do not establish hardware reset state.

- PS5 startup imports below are opt-in by their exact names in `RELIFT_ORBIS_ASSUME`; absence keeps the named stop. The accepted argument shapes are inferred. The console ABI, results and effects are unmeasured. No compatible published PS5 contract or native measurement is used for these behaviors. APR reuses Relift's existing pre-inode64 stat serializer, based on the BSD-licensed FreeBSD 9 `sys/sys/{stat,_types}.h` and `sys/amd64/include/_types.h`; that documents the record used, not the APR export.
- `_sceKernelSetThreadAtexitCount` and `_sceKernelSetThreadAtexitReport`: accept an executable first argument once per import and return zero. They do not register callbacks or update state. On PS5 register a distinct callback for each, vary registration order and repeat calls, then observe callback arguments, count changes, unload and thread exit ordering, and return values.
- `_sceKernelRtldSetApplicationHeapAPI`: accepts a non-null table pointer with one readable byte once and returns zero. Relift records but does not use the table. On PS5 supply a guarded table with instrumented guest allocators and record which slots are read or invoked during library load, unload and subsequent allocations; check return values and repeated registration.
- `sceKernelGetSanitizerNewReplaceExternal` and `sceKernelGetSanitizerMallocReplaceExternal`: ignore argument slots, each returning null once. No replacement routines are installed. On PS5 compare fresh executions with and without instrumentation, recording return values, writes through arguments and any callable target or table layout; test repeat queries.
- `sceKernelAprGetFileStat`: requires a live resolved 32-bit APR ID and 120 writable bytes; returns zero after writing the existing stat record. On PS5 compare a known file's APR and pathname results and record byte extent and per-field values using guarded output. Measure invalid/stale IDs and unwritable output separately.
- `sceSaveDataCreateTransactionResource` and `sceSaveDataDeleteTransactionResource`: after SaveData initialization, create accepts low 32-bit sizes zero or `0xc0000`, returns a positive local handle, and optionally allocates an internal zeroed workspace. Delete accepts a live nonzero 32-bit handle, frees its workspace and returns zero. The 16-resource cap is local, not a native limit. Neither call opens, commits or mounts a save. Measure output registers, memory effects, accepted sizes, capacity, duplicate/stale handles and lifecycle across initialization and termination on PS5, then check whether later save calls consume these resources.
- `sceTextToSpeech2Initialize`: ignores argument slots and returns inferred `0x8002002d` (EOPNOTSUPP) without starting an engine. Measure accepted options, writes, real error values and side effects for fresh and repeated native initialization with speech available and unavailable.
- `_sceKernelRtldThreadAtexitIncrement` (inferred, no native measurement): the exact opt-in accepts a non-null pointer to eight readable bytes and returns zero without incrementing a thread atexit count. Measure the return register and memory, per-thread count, and module unload behavior before and after repeated calls on a PS5.
- `sceVideoOutSetGlobalBlendSpace`: defaults to the `unverified blend-space selector` stop. The exact opt-in accepts first argument `1`, ignores the other slots and returns inferred success without changing blend state. A call with the first three argument slots `(1, 0, 0)` does not establish the signature, return value or even whether `1` selects a blend space or identifies a port. Does it affect composition of VideoOut layers, the output transfer function, or neither for a single opaque plane? On a PS5, compare fresh runs with the call omitted and with `(1, 0, 0)` at the same point before the flip. Record the return code, firmware, pixel format, SDR/HDR and range settings. Use authored UNORM and sRGB targets with known RGB ramps, opaque patches and 50% source-alpha blends over black and over color. Fence and read back the scanout allocation; independently capture the display output if possible, first with one plane and then with a known translucent layer. Compare identical input bytes across runs to separate draw-time writes from display composition. Raw buffer bytes alone cannot establish the output transfer function.

- `sceVideoOutRegisterBuffers2` (console measured by a third party, base PS5 FW 13.40): mihawk-99/PS5_Vulkan `7f492b4c` (GPL-3.0-or-later), `docs/HARDWARE_FINDINGS.md:3773–3790`, via mihawk-99/PS5_Mesa `7b59ef2`, `src/vulkan/wsi/wsi_common_videoout.c:69–99,163–168,451–487` (MIT), facts only. For 64 KiB R_X BGRA `0x8000000000000000`, sets 0–2 were 3840×2160 at 0–4, 2560×1440 at 5–9 and 1920×1080 at 10–14. Only the subsequent 1280×720 set 3 at 15–19 returns `0x80290001`; set and index limits cannot be distinguished. Multi-set RGBA `0x8000000022000000` is unmeasured. Relift registers the measured BGRA ranges but stops before scanout rather than assuming the RGBA tile mapping.

- `sceAgcDriverSubmitDcb` (console measured by a third party, mihawk-99/PS5_Vulkan `7f492b4c`, GPL-3.0-or-later, observations only): `src/diagnostics.cpp:195–201,1746–1777` and `docs/M5_PHASE_C.md:9247–9269`, `docs/HARDWARE_FINDINGS.md:3298–3311` support control bytes 0 and 1 on a single DCB. Other flags and multi-DCB remain unsupported. Start-time observations do not establish a fence or a no-op for `sceAgcSuspendPoint`; its local acknowledgment is described below.

- `sceAgcDcbSetFlip` (console measured by a third party, mihawk-99/PS5_Vulkan `7f492b4c`, GPL-3.0, observations only): `docs/M5_PHASE_C.md:1019–1050`, `docs/HARDWARE_FINDINGS.md:250–257,3330–3339` and `golden/runner/m2-solid-2.json:74–92` establish encoding-time suffixes through 10 and both additive buffer fields through index 4. Later suffixes and wrap remain stops by default; invalid handles still stop. Without an open port, the cursor and buffer were unchanged; `src/diagnostics.cpp:21801–21804` cannot distinguish a null result from the original cursor.

- PS5 AGC local controls. Every inferred import requires its exact name in `RELIFT_ORBIS_ASSUME`; without it, the named stop remains. The warning is once per successful local assumption, per process. These controls are not console verification and do not enable additional submit shapes.
  - **`sceAgcInit_0090`: inferred.** Accept version 13 with a readable and writable zeroed 64-byte record and acknowledge without writing or retaining it. Measure the exact export's returns, guarded write extent and state effects for first and repeated calls, other versions, nonzero records and inaccessible or short records.
  - **`sceAgcCreateInterpolantMapping_10000`: partly measured, local mapping inferred.** obSCEne `de5efc40` (MIT OR Apache-2.0) `census.c:2351–2369`, `report-20261013-172400:26445–26448` show eight identity pairs for empty semantics, not 32 or the write extent. Mesa `d31140da86c68e665afb20119f9248beab56c65b` (MIT), `src/amd/vulkan/radv_cmd_buffer.c:3976–4024,4339–4355`, `src/amd/vulkan/radv_shader_graphics.c:512–526` documents the related GFX10 hardware linkage and supplied halves, not this AGC record. The local path admits readable v24 unfused vertex shaders and an optional v24 pixel shader, links unambiguous semantics in pixel order, uses five-bit slots and pixel/half flags, writes 32 register-value pairs with an identity tail, and ignores arguments 4–6 and unused vertex metadata. Measure guarded output extent, null pixel behavior, reordering, unmatched/duplicate semantics, partial/full halves, flags and arguments 4–6 on the exact PS5 export.
  - **`sceAgcSuspendPoint`: inferred.** With an open primary port and a queued or retired flip, return success without waiting or changing queue state. Main's submissions are synchronous: this does not model outstanding async queue workers, suspension, or resume. On console compare empty, queued, retired and interrupted work, outstanding compute, and an actual suspend/resume, recording producer and tail markers and timing separately from the return.
  - **`sceAgcAcquireMemSetEngine`, `sceAgcCondExecPatchSetEnd`, `sceAgcAsyncCondExecPatchSetEnd`, `sceAgcQueueEndOfPipeActionPatchAddress`, `sceAgcQueueEndOfPipeActionPatchData`, `sceAgcRewindPatchSetRewindState`: inferred patch ABI.** The local path edits a matching existing Type-3 packet only: acquire/rewind toggle bit 31 from the low-byte selector, conditional forms set the low 14 bits of the last DWORD to the aligned forward skip count, and release patches change only the validated address or immediate data pair. The rewind state store uses host release ordering, not proof of hardware visibility. AMD PAL `c5e800072a32f68b6ccc4422936d96167c6e0728` (MIT), `src/core/hw/gfxip/gfx9/chip/gfx9_plus_merged_f32_me_pm4_packets.h:99–229,2649–2789`, `gfx9_plus_merged_f32_mec_pm4_packets.h:390–445,2077–2101`, and `gfx9_plus_merged_f32_pfp_pm4_packets.h:599–646` document packet fields, not the PS5 patch calls. On console capture guarded old/new full packets and return values, test invalid headers/selectors/ranges, first/last skip counts and predicate branches, and observe the destination/fence/consumer on separate queues. Check live rewind publication against independently timed producer and command-fetch markers.
  - **AGC packet reservation sizes:** The 30 additional fixed and 11 argument-dependent queries in [the reservation tests](docs/coverage/ps5/agc-reservations.md) follow an older public SDK. If a size differs on the target firmware, a title can reserve the wrong amount of command-buffer space. Check each return and corresponding packet cursor delta on firmware 13.60 before claiming parity.
  - **`sceAgcCbReleaseMemGetSize`, `sceAgcAcbAtomicMemGetSize`, `sceAgcDcbAtomicMemGetSize`, `sceAgcAcbCondExecGetSize`, `sceAgcAcbRewindGetSize`, `sceAgcDcbEventWriteGetSize`: documented packet sizes, inferred HLE results.** AMD PAL `c5e800072a32f68b6ccc4422936d96167c6e0728` (MIT), `src/core/hw/gfxip/gfx9/chip/gfx9_plus_merged_f32_me_pm4_packets.h:485,2789` and `gfx9_plus_merged_f32_mec_pm4_packets.h:378,445,2101` give 9/8 DWORDs for ATOMIC_MEM/RELEASE_MEM and 5/2 for COND_EXEC/REWIND. Mesa `d31140da86c68e665afb20119f9248beab56c65b` (MIT), `src/amd/common/ac_cmdbuf.h:401–405` uses the short two-DWORD EVENT_WRITE, not an addressed form. Relift returns 32, 36, 36, 20, 8 and 8 bytes respectively; the opt-in event query also returns 16 bytes for exactly 0x38 and 0x39 per the older OpenAGC ABI, rejecting other types outside the local simple-event allowlist. Measure each exact export's return and builder cursor delta across supported and writable/unwritable operand forms, varying flags, event type and addresses independently to detect dynamic reservation or rejection.
  - **`sceAgcDcbSetFlipSequence`: inferred opt-in name, not a new import.** `sceAgcDcbSetFlip` keeps the first ten measured mode-one primary-buffer encodings, then continues modulo 256 only with this exact control. Invalid/closed ports, incompatible flags and buffer indices still stop. On console record the release packet context, reserved span and return across calls 10/11, 255/256/257, port reopen, other indices and modes, encoding without submission separately from queue retirement.

- PS5 ES/GS fusion: `AgcExportHalf` still gates size and `AgcGeometryFusion` additionally gates publication. Kyty `4733b7e1` `Shader.h:905–995` and obSCEne `de5efc40` `report-20261013-172400.log:22884–22963` support the relocated table model, not stage 4/6 fusion. Compare size, alignment, fused header and all ten SH pairs on console, varying wave size and register pressure. The measured 5/7 pair is not an oracle for 4/6.

- PS5 compute: apart from the dense typed grids above, only a sparse guarded 3D image store with proven distinct launch coordinates runs as one grid. Dense image attempts, retries and other live views retain ordered workgroups. Extending this needs disjoint memory and deterministic fault proofs, not just identical final output on a sample.

- Compute and draw copyback compare the final image with the input snapshot. The CPU may update independent bytes during execution, including neighbors in one word: publication must leave them alone. Order access to the same byte before submission or after completion. Compute uses aligned release stores within changed runs, not atomic publication of a whole word with unchanged lanes or of a dispatch. Neither a store equal to the snapshot nor a change followed by a restore is distinguishable from no store. Do not infer a winner for overlapping unsynchronized writes or use snapshot copyback for system-scope CPU/GPU atomics. Measure those separately on PS5 with an ordered control and an alias; exact store tracking alone would not serialize an atomic read-modify-write.

- PS5 `sceAgcCbNop`: count four has a measured 16-byte size query, not a measured packet. obSCEne `de5efc40` `report-20261013-172400.log:24060–24077` covers the short builders. Only `RELIFT_ORBIS_ASSUME=sceAgcCbNop` extrapolates the header-only write to 3–16,384 words. This is inferred from the PM4 type 3 count field, not measured: `n - 2 = 0x3fff` would encode `0xffff1000`, the one-word NOP. The size query still returns 65,540 bytes for 16,385 words; that does not imply the builder can emit it. On console compare query, builder return or refusal, cursor delta, header and prefilled payload for 3, 4, 5, 16–18 and 16,383–16,385 words. Repeat one word short, recording callback arguments, replacement span and untouched guards.

- Console: Whether a constant read can cross adjacent mappings is unknown. Relift restricts new wide anchors to one locked span; compare `S_LOAD_DWORDX8/X16` sentinels and faults across a page in one allocation versus two adjacent allocations with identical rights.

- Missing: In progress. Clear PS5 executables run via the Orbis CLI with the Zen 2 profile; the synthetic exit fixture and tiled RGBA8 flip tests are not full AGC support. Mode-one `sceAgcDcbSetFlip` encodes the first ten primary-port calls. By default the eleventh stops because later suffixes and wrap remain unknown. Other output layouts, post-registration status and flip release-label waits remain incomplete. General guest wave packing and graphics export routing are not established by compute known answers.
- PS5 index width after `DRAW_INDEX_AUTO`: Mesa `d31140da` (MIT), `src/amd/vulkan/radv_cmd_buffer.c:7907–7912,11833–11842,14677–14683` re-emits `VGT_INDEX_TYPE` on GFX7+; `DRAW_INDEX_2` has no width. The ME firmware exception in `src/amd/common/ac_cmdbuf.h:349–356` concerns the register packet on GFX9, not retention. PS5 behavior is unknown. By default a missing restore stops. Only `RELIFT_ORBIS_ASSUME=RELIFT_ORBIS_KEEP_INDEX_TYPE` lets `DRAW_INDEX_2` reuse a prior explicit C243 write; it never supplies an unwritten width or restores offset draws. On PS5 measure authored 16- and 32-bit triangles with distinguishable in-bounds index interpretations, before and after an intervening AUTO, with and without re-emitting the width. Record packet words, firmware, completion and exact pixels.

- Indexed draws: Mesa `d31140da`, `src/amd/registers/gfx103.json`, names `VGT_INDEX_TYPE` bit 14 `DISABLE_INSTANCE_PACKING`. With one instance there is no second instance to pack. Relift accepts the bit for 8-, 16- and 32-bit indices only when the instance count at the draw is one. Multi-instance draws with the bit set still stop, regardless of register write order.

- PS5 filled NGG rectangles: `AgcFilledNgg` assumes the v13 getter value `PA_STEREO_CNTL=04000000` does not alter a passthrough draw. No console measurement of bit 26 on rectangles; compare zero and that word with `GE_STEREO_CNTL=0`, distinct viewport scissors and sentinel slices. Other nonzero stereo words still stop.

- PS5 initial draw context: does a fresh queue actually apply the AGC defaults before the first draw, and what survives a second submission? The v13 getter is measured, not its application. Context offsets and words in hex, **getter / AMD GFX10.3 CLEAR_STATE**: `000 DB_RENDER_CONTROL 0/0`, `080 PA_SC_WINDOW_OFFSET 0/0`, `081 PA_SC_WINDOW_SCISSOR_TL 80000000/80000000`, `082 PA_SC_WINDOW_SCISSOR_BR 40004000/40004000`, `201 DB_EQAA 10000/0`, `202 CB_COLOR_CONTROL cc0010/0`, `210 PA_STEREO_CNTL 04000000/0`, `292 PA_SC_MODE_CNTL_0 2/0`, `293 PA_SC_MODE_CNTL_1 06020000/0`, `2dc DB_ALPHA_TO_MASK aa00/0`, `2f8 PA_SC_AA_CONFIG 0/0`. See obSCEne `de5efc40` `reports/hardware/report-20261013-172400.log:14526,14562,14580,14593,14691,14727,14733,14745,14757,15105` and Mesa `d31140da` `src/amd/common/ac_shadowed_regs.c:2158,2200-2202,2509-2510,2524,2541-2542,2613,2629`. Only the tested single-sample fields agree for `201/293/2dc`; `292` agrees on MSAA but not viewport scissoring. For a nonzero target mask, or a color export with no mask written, an unwritten `CB_COLOR_CONTROL` stops by name. Normal copy without `CB_TARGET_MASK` also stops. Prior writes in the same PM4 context count, including explicit zero. The effect of stereo bit 26 is unknown. An unwritten window edge stops by name unless `RELIFT_ORBIS_ASSUME` includes `window-scissor`; this uses only missing edges at draw time. Measure each omitted word on PS5 in an authored fresh context before any setting packets, compare with explicit controls and repeat after a distinct prior submission. Use supported context readback for exact words; pixel differences on a sentinel target with offset and narrow viewport prove only the sensitive fields.
- Unwritten `PA_SC_MODE_CNTL_0.VPORT_SCISSOR_ENABLE` (`292[1]`): the draw path currently treats this bit as off if no write was seen. The AGC v13 getter enables it; AMD GFX10.3 CLEAR_STATE does not. A nonempty screen/window/generic intersection can therefore leak pixels into other views on AUTO, indexed and offset-indexed draws (including rectangles, triangle strips and NGG) if the selected viewport scissor is narrower or empty. No coverage difference if it contains the whole intersection. Requiring proof before drawing would block the common first draw in `submit_graphics` (including rectangle start-state tests), `pm4_gfx10_rectangle_blend_clamp`, `pm4_gfx10_rectangle_dcc_expanded`, `pm4_gfx10_vulkan_scissored_draw` and `native_ps5::draw::whole_draw`. On PS5 use a fresh queue per arm, explicitly set all other state, draw over a sentinel through a wide window and a narrow, offset selected viewport scissor. Compare the border and interior when `292` is omitted, written as zero or written as two. Repeat with a nonzero viewport index and after a prior submission changed the bit to distinguish initial state from carry-over.
- PS5 texture layout: [PS5 Vulkan 7f492b4c](https://raw.githubusercontent.com/mihawk-99/PS5_Vulkan/7f492b4c/docs/HARDWARE_FINDINGS.md) `docs/HARDWARE_FINDINGS.md:27–37,1697–1709` reports a console RGBA8 coordinate card and a match for all 16,384 texels in one single-sample, four-byte `64KB_R_X` tile to the Navi10 non-RB+ 16-pipe, 256-byte-interleave AddrLib row 22. This constrains the permutation without reading the register. It does not establish every pipe/bank XOR, format, mip tail or depth layout. A constant eight-byte color readback (2022–2033) cannot distinguish pixel permutations. A mismatch can shuffle blocks even if rendering and sampling through the same model agree. The obSCEne `de5efc40` `src/probe/sections/agc_batch7_checks.inc:924-935` configuration and anchors are literals; the hardware register probe skipped (`report-20261013-172400.log:19573-19577`). On PS5 render an authored 256x256 RGBA8 surface with bytes `(x,y,x XOR y,255)`, pitch 256 texels, single sample, slice and mip zero, no DCC, blending or sRGB. Fence, flush and read the raw allocation without detiling. Compare every tagged texel at its predicted offset, first at zero and then at a known nonzero pipe/bank XOR. A decoded image, CPU round trip or another GPU cannot establish the PS5 layout. Repeat separately for other texel sizes.
- GFX10 non-RGBA8 layouts: AMD PAL `c5e800072a32` and Mesa `d31140da86c6` agree on the Navi1x `gfx10SwizzlePattern.h` rows. `pm4_gfx10_addrlib_nonzero_tile` checks the second tile in the second row at three tiles per pitch for 1-byte R_X, 1/2-byte Z_X and 8/16-byte R_X with XOR `0x89`, plus 2/8/16-byte 4KB_S without XOR. These are element widths, not new sampled formats. `orbis_gfx10_submit_graphics_block_compression` checks R_X BC1 and BC5 in 4x4-texel block units with XOR `0xCF`, including separate tail views at levels 1–3. Single-level tiled arrays require the NIBBLE2[74] slice XOR in addition to a slice stride. Mipmapped arrays and non-power-of-two tiled mip chains still stop. Verify raw bytes for each width, tail transition and nonzero slice on console before generalizing the model.
- Console: Lane-local predicate support does not establish guest wave placement; observable placement remains partial. Packed indexed and multi-instance legacy vertex draws stop when wave placement is observable. A native PS5 trace must establish wave boundaries, lane IDs, entry EXEC, VertexID/InstanceID, duplicate-index reuse and export routing across reordered indices, base offsets, restart, and partial waves.
- GFX10 RGBA32 FLOAT: standard component order, single target and full 32_ABGR export. Integer 32_ABGR needs proof of shader output type, not just its SPI export width. No RGBA32 blending or nonstandard swaps.
- GFX10 `4KB_S` color targets use the same 1/2/4/8/16-byte pattern as texture reads. Single sample, base level and slice zero only. The base is 4 KiB aligned, without XOR or compression. Other standard and display color modes remain unverified.
- PS5 [live queue witnesses](runtime/guests/orbis/live_owner.h) are isolated tests only. No guest publication: require exact enclosing PM4 holder identity, continuous exclusion of external users and aliases, and an ordered final sink with cancellation and device-loss handling before enabling any checked draw.
- PS5 [color span publication](runtime/guests/orbis/ps_spans.h) is isolated-fixture only: linear and `64KB_R_X` GPU-only targets, not live draws. The collector stages R_X RGBA8 DCC expanded, constant and SINGLE blocks with color. Two-target DCC is collector-only; ordinary draws use no collector and admit DCC only on a sole CB0. With color, the same transaction accepts plain linear or `64KB_Z_X` D16/D32 and separate S8 only with D32 Z_X. The HTILE entry requires an already decoded GFX10 draw and clear registers; only ordinary canonical expanded and fast-clear keys on full 8×8 blocks are supported, not compressed masks or partial blocks. Depth-only draws, extra layers, other DCC views and keys, aliases, CPU-visible targets and live input, writer and queue ownership remain stops.
- GFX10 tiled color: `64KB_R_X` uses the texture address equations for the existing R8/RG8 UNORM, RG32/RA32 FLOAT and RGBA16 views. Only base mip, slice zero, single sample; no separate FMASK storage. The 128×64 element tile follows PAL `c5e800072a32` `gfx10SwizzlePattern.h:586` and Mesa `d31140da` `gfx10SwizzlePattern.h:570`, PATINFO[23], not a console permutation measurement.
- GFX10 8-bit and packed color views are restricted to `color_format.h` exact INFO words, full non-blended SPI exports and Vulkan transfer and attachment features. R8 and RG8 sRGB views are optional in Vulkan; devices without attachment or transfer support need a fallback. Signed 2:10:10:10 images are refused even when advertised: Mesa `d31140da` `radv_formats.c:472–482` disables them. Vulkan `fundamentals-fpfixedconv` requires signed +1 to encode as 2^(b−1)−1, so A2B10G10R10_SNORM (0,0,1,1) must be `0x5FF00000` (B=511, A=1). The llvmpipe fixture exited 34 (guest check failed), not 33 (matched); these are statuses, not channel values. The failure is not a rounding choice; the failing stage was not isolated. RGB9E5 needs a full RGB mask and expanded metadata; llvmpipe lacked attachment support, so only the refusal was tested. 8-bit storage requires wholly expanded pages. Unsupported swaps, scaled types, depth views, and 32-bit integer exports have no proven mapping. No new MRT or direct-sampling cases.
- GFX10 R16 and RG16: standard component order with FLOAT, UNORM, SNORM, UINT or SINT, unblended full matching ABGR export. Other swaps, blend exports and new mixed-MRT combinations remain unverified.
- GFX10 linear UNORM8: current unblended exports specialize half-up, but older modules without SpecId `0x554e` and post-blend writes use host conversion. Vulkan permits 127 or 128 for 0.5. PS5 tie behavior is unmeasured; quantizing before blending changes blend inputs.
- GFX10 color DCC: on the same slot-zero `0x180028` setup, RG8, R32F, RG32F/RA32F, R16, RG16, RGBA16 and RGBA32F accept `FF` and constant endpoints. R8/A8 require every byte of each metadata page to be `FF`: pattern 23 aliases 16×16 block origins (0,0) and (16,16). One-channel views require equal endpoints. Mesa `d31140da` `gfx10SwizzlePattern.h:5859–5863` gives the pipe-aligned key rows for 1/2/4/8/16-byte elements. `10` remains RGBA8-only. Other DCC views, nonstandard controls, multisampling, compressed write-back and metadata on multiple simultaneous color attachments remain unproved.
- GFX10 DCC: The single-sample `64KB_R_X` RGBA8 UNORM color target (slot zero, `DCC_CONTROL=0x180028`) and ordered indirect combined RGBA8 UNORM/sRGB level-zero views use the same active 8×8 keys: `FF` expanded, `00/40/80/C0` constant endpoints, `10` block origin. Target writes expand active blocks, retain metadata padding and publish after color, before the following label. Mesa `d31140da` `gfx10SwizzlePattern.h` pattern 25, `ac_formats.c:752–767`, `ac_descriptors.h:29–38`, `radv_meta_clear.c:1426–1493` and `radv_meta_nir.c:805–844` support this model, not console parity. Register clear (`20`), other compressed keys, aliased metadata, direct sampled DCC, multisampling and compressed write-back remain unsupported. Compare raw metadata, partial-block blends and adjacent pixels before and after a fenced PS5 draw with nonzero pipe XOR.
- PS5 tiled sampling: the 2D `64KB_R_X` and `4KB_S` calculations follow Mesa `d31140da86c6` GFX10 AddrLib (`ComputeSurfaceInfoMacroTiled`, `ComputeSurfaceAddrFromCoordMacroTiled`, `gfx10SwizzlePattern.h`), checked against PAL `c5e800072a32`. The tests use absolute slice numbers for R_X pipe XOR and 256-byte tail slots for S. Confirm on hardware with distinct raw layer and level tags, including nonzero BASE_ARRAY. Arrays still require a single allocation level. Tiled mip allocation dimensions must be powers of two; filtered tiled chains are limited to 4KB_S RGBA8. Console-specific swizzles, metadata and 3D tiling are not inferred from these tables.
- Sampler anisotropy: Ordered indirect `64KB_R_X` RGBA8 2D level-zero views with native implicit derivatives support the normalized 4× anisotropic bilinear, linear mip mode. Vulkan footprint and precision are driver-dependent. Other sampler forms and insufficient Vulkan features or limits retain named stops.
- PS5 live-compute scalar buffer bounds: AMD [RDNA 2 ISA 70648 §7.2.1, p. 52](https://gpuopen.com/download/rdna2-shader-instruction-set-architecture.pdf#page=60) says “Buffer constant fields used: base_address, stride, num_records. Other fields are ignored.” It also says “Stride is used only for memory address bounds checking, not for computing the address to access.” The pseudocode leaves the cache helper’s size units unclear. [§8.1.8 Table 37, p. 65](https://gpuopen.com/download/rdna2-shader-instruction-set-architecture.pdf#page=73) gives `NUM_RECORDS` “In units of stride if (stride \>=1), else in bytes,” but [§8.1.5 Table 33, p. 60](https://gpuopen.com/download/rdna2-shader-instruction-set-architecture.pdf#page=68) gives bytes for unswizzled buffers. Live PS5 compute uses `NUM_RECORDS * max(stride, 1)` as a compatibility inference, not a hardware measurement. The independent indexed-sampler recipe retains its stricter bound. §7.5 p. 54 does not specify an out-of-range return value; live compute still refuses a scalar read if any of its dwords is outside the descriptor. Compare authored PS5 reads just inside and just past `NUM_RECORDS` bytes and just inside and just past `NUM_RECORDS * stride`, with distinct sentinel data in guarded memory behind the descriptor span, before claiming console parity.

- PS5 indexed sampler bounds: for unswizzled `S_BUFFER_LOAD_DWORDX4` with stride 16, the runtime accepts only complete 16-byte reads within `NUM_RECORDS` bytes. RDNA 2 §7.2.1 leaves the cache size units unclear; Table 33 counts bytes for unswizzled buffers. Reads that fit only if `NUM_RECORDS` counts records stop as ambiguous. A console probe with 128 records and distinct sampler values at indices 7, 8 and 127 can distinguish those bounds.
- PS5 texture descriptor `RESOURCE_LEVEL`: ordered inline RGBA8 2D `64KB_R_X`, level 0, accepts bit 95 clear, as emitted by AnyPS5 `ae8714c0a2f0` `Graphics/src/GuestTextureResource.cpp:533–540` and exercised by its `tests/GuestTextureResource.cpp:79`. Direct descriptors and reserved bits retain their stops; this is not a generic RDNA 2 rule.
- PS5 indexed R8_UNORM `000R`: [AnyPS5 GuestTextureResource.cpp:502–543](https://github.com/boykopovar/AnyPS5/blob/ae8714c0a2f021019b6cb93b16ddec3276c78984/core/libs/prx/libSceAgcDriver/Graphics/src/GuestTextureResource.cpp#L502-L543) maps R64KBX to mode 27 and packs only dimensions in word 2. `Graphics/src/TextureFormat.cpp:27` identifies format 1. Accepting clear `RESOURCE_LEVEL` here is a compatibility inference, not hardware proof.
- Only ordered version 4 single and version 6 paired indexed images, independently per slot: 2D `64KB_R_X`, zero pipe/bank XOR, base/last/max level and MIN_LOD zero, PERF_MOD 7 only, no pitch override, metadata or other controls. Require normalized 1× clamp-last XYZ, bilinear XY, linear Z and mip, LOD 0 through 4095/256, no bias, TRUNC_COORD clear and otherwise zero sampler controls. The existing linear R8 and BC exceptions are unchanged. No new direct, inline or snapshot normalization.
- `pm4_gfx10_indexed_r8_level` samples each binding separately with an implicit sampler. It checks every texel at 12×44, 256×256 and 262×266, and checks pitch, padded rows, last offset and a 16×16 reduction of a constant 3840×2160 image paired with a distinct linear 2048×2048 image. It does not test console filtering.
- PS5 indexed block compression: treating clear `RESOURCE_LEVEL` like indexed BC3 is a compatibility inference, not hardware proof. [AnyPS5 descriptor builder](https://github.com/boykopovar/AnyPS5/blob/ae8714c0a2f021019b6cb93b16ddec3276c78984/core/libs/prx/libSceAgcDriver/Graphics/src/GuestTextureResource.cpp#L502-L543) and its `tests/GuestTextureResource.cpp:79` pack only width and height into word 2, independently of format. The builder accepts format codes below 512 and maps standard 4KB to tile mode 5. It does not prove the sampler or `PERF_MOD` setting.
- Apply this rule separately to the ordered version 4 single image and each version 6 binding: identity 2D `4KB_S`, zero base/last/max level and MIN_LOD, only PERF_MOD 7 in word 5, no pitch override, metadata, swizzle or reserved bits. No change to direct or snapshot views, linear or `64KB_R_X` blocks, arrays, 3D or the earlier BC3_UNORM rule.
- The new indexed BC forms require normalized clamp-to-last on all axes, 1× bilinear min/mag, linear Z and mip, LOD 0 through 4095/256, zero biases, TRUNC_COORD clear and no other controls. A single 2D level has no Z axis or second mip. `pm4_gfx10_indexed_bc1_level` checks 8-byte blocks, 32×16-block tiles, padded pitch, UNORM and punch-through alpha at 12×44, 128×64 and 134×70 with a portable implicit sampler. It does not test native console filtering or perspective interpolation.
- [AnyPS5 TextureFormat.cpp:100–113](https://github.com/boykopovar/AnyPS5/blob/ae8714c0a2f021019b6cb93b16ddec3276c78984/core/libs/prx/libSceAgcDriver/Graphics/src/TextureFormat.cpp#L100-L113) identifies BC1 (169/170), BC2 (171/172), BC3 (173/174) and BC7 (181/182), UNORM/sRGB respectively. All use RGBA; the clear-bit interpretation is inferred for each format. The indexed sampler tests sample authored blocks at texel centers. The sRGB oracle expects green 85 to round to 23 after linearization and leaves alpha linear. BC2/3/7 use 16-byte blocks in 16×16-block tiles at 12×44, 64×64 and 70×70. The BC7 fixture uses mode 6; Vulkan decodes the blocks. At 2048×1024 the test checks the BC7_UNORM descriptor and final block offset, not pixels.
- For BC4_UNORM (175) and BC5_UNORM (177), accept only `R001` and `RG01` respectively. The same AnyPS5 word-2 inference applies, not hardware proof. Set- and clear-bit tests sample the single image and both orders against a different BC1 image, checking both bindings at each size, including independent red and green endpoints for BC5. Other selectors keep the clear-bit refusal. BC4/5 SNORM (176/178) and BC6H UFLOAT/SFLOAT (179/180) retain `unsupported texture FORMAT`.
- PS5 live-compute untyped dword V# `RESOURCE_LEVEL`: follow the ordered NGG compatibility inference for `BUFFER_{LOAD,STORE}_DWORD{,X2,X3,X4}` only. AMD [RDNA 2 ISA 70648 §8.1.4 Table 31, p. 59](https://gpuopen.com/download/rdna2-shader-instruction-set-architecture.pdf#page=67) says the derived format “ignores the resource definition” except for `INVALID`, and uses identity component selection, not resource `DST_SEL`. [§8.1.8 Table 37, p. 65](https://gpuopen.com/download/rdna2-shader-instruction-set-architecture.pdf#page=73) still says resource level “Set to 1.” Allowing it clear is not a claim about console hardware. Keep the formatted and typed descriptor policies unchanged. An authored console comparison of otherwise identical untyped reads with bit 120 set and clear would isolate that bit.
- Shader mip selection: Linear combined RGBA8 views have a checked mip snapshot and Vulkan point/trilinear filtering. Guest `IMAGE_SAMPLE` with a derivative-dependent mip choice still stops when the shader lowering supplied explicit LOD zero in place of derivatives. The authored renderer fixtures test explicit LOD and do not establish lifted implicit LOD behavior.
- `GLOBAL_ATOMIC_SWAP_X2`: Alternate roots and vertex/pixel atomic side effects remain unverified.
- `GLOBAL_ATOMIC_CMPSWAP_X2`: Alternate roots and vertex/pixel atomic side effects remain unverified. The new value precedes the comparison qword in DATA (AMD [RDNA 2 ISA §12.18, p. 233](https://gpuopen.com/download/rdna2-shader-instruction-set-architecture.pdf#page=233)).
- `GLOBAL_ATOMIC_ADD_X2`: Alternate roots and vertex/pixel atomic side effects remain unverified.
- `GLOBAL_ATOMIC_SUB_X2`: Alternate roots and vertex/pixel atomic side effects remain unverified.
- `GLOBAL_ATOMIC_SMIN_X2`: Alternate roots and vertex/pixel atomic side effects remain unverified.
- `GLOBAL_ATOMIC_UMIN_X2`: Alternate roots and vertex/pixel atomic side effects remain unverified.
- `GLOBAL_ATOMIC_SMAX_X2`: Alternate roots and vertex/pixel atomic side effects remain unverified.
- `GLOBAL_ATOMIC_UMAX_X2`: Alternate roots and vertex/pixel atomic side effects remain unverified.
- `GLOBAL_ATOMIC_AND_X2`: Alternate roots and vertex/pixel atomic side effects remain unverified.
- `GLOBAL_ATOMIC_OR_X2`: Alternate roots and vertex/pixel atomic side effects remain unverified.
- `GLOBAL_ATOMIC_XOR_X2`: Alternate roots and vertex/pixel atomic side effects remain unverified.
- `GLOBAL_ATOMIC_INC_X2`: Alternate roots and vertex/pixel atomic side effects remain unverified.
- `GLOBAL_ATOMIC_DEC_X2`: Alternate roots and vertex/pixel atomic side effects remain unverified.
- Floating `GLOBAL_ATOMIC_FCMPSWAP_X2` (`global:0x5e`), `GLOBAL_ATOMIC_FMIN_X2` (`global:0x5f`), and `GLOBAL_ATOMIC_FMAX_X2` (`global:0x60`) with DLC set remain unsupported. Authored gfx1036 tests left memory unchanged and returned zero with GLC set; both requested GTT and requested VRAM runs agreed. An authorized PS5 probe must compare the final qword and the returned qword with DLC off and on, both GLC settings, and identical input bits. The gfx1036 result does not establish PS5 behavior.
- GDS ownership and reset on PS5 are unknown. On an authorized PS5, preload a unique GDS sentinel and compare reads across successive dispatches, distinct queues and contexts, and context/process teardown and recreation; record which boundary preserves, isolates, or clears the bytes.
- `V_CVT_F32_F16`, `V_CVT_U16_F16`, and `V_CVT_I16_F16` stop in wave64 compute. On gfx1036 Mesa 26.2.6, the same validated ten-output SPIR-V module showed 79,476 differing words per 65,536-input bank under normal pipeline optimization and zero with optimization disabled. Keep the stop until the normally optimized pipeline matches exact native AMD readback in the full fixture; the no-opt result is diagnostic, not a runtime policy or PS5 silicon claim.
- `V_CVT_F32_F16` refuses nonzero OMOD with FP32 output denormal flushing. Native gfx1036 observed scaling in these modes and no scaling when FP32 output denormals are preserved; translated scaling is not verified. The integer and normalized half conversion results ignored encoded CLAMP and OMOD for all half words in the audited denormal settings.
- Why: Correct headless execution or presentation of a prepared buffer does not prove that a guest draw, its synchronization and its displayed output agree.
- Where: `guests/orbis/stage/`, `runtime/guests/orbis/videoout.c`, `runtime/guests/orbis/agc_flip.c`, `runtime/guests/orbis/pm4_gfx10.c`, `gpus/amdgpu/`.
- Read first: `docs/coverage/ps5/formats-notes.md` and the VideoOut and ISA rows in `docs/coverage/ps5/notes.tsv`.
- Verify: Extend packet-to-pixel tests with one unsupported layout or flip at a time. Assert output, event order and label state; separate host-backend agreement from public console evidence.

#### Local services, audio and input (medium per family; partial synthetic and public probe evidence)

- `sceSaveDataMount3`: [native PS5 probe](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261014-004800.log#L8088-L8096) did not bind. For a disposable existing slot, measure the guarded request, result and returned mount path separately for read-only and read-write. Verify write denial, persistence after unmount, and missing-slot and unknown-flag failures without publication. Do not substitute Mount2.
- `sceSaveDataDirNameSearch`: [native search](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261014-004800.log#L19562-L19565) did not bind. With two matching slots and one nonmatch, compare literal, prefix, case and wildcard filters at capacity one in both orders. Record total versus returned counts, names, tails and error writes. A populated filtered search still stops.
- `sceAvPlayerIsActive`: [the probe](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/src/probe/sections/base.c#L3107) reads an int. Before source, [one run](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261014-004800.log#L1421) reports `0x1392801`, [another](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261017-gt-census.log#L1694-L1700) `0xd52c01`. Zero streams do not prove inactivity. Confirm the return width with a typed declaration and measure immediately after InitEx, refused PostInit, Stop and Close; include a wrong handle.
- `sceAudioOutGetPortState`: [the PS5 probe](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/src/probe/sections/media.c#L1536-L1567) queries before submitting. PS4 MAIN route bytes differ. On a PS5 record the return and two complementary guarded fills before and immediately after one successful MAIN512 S16 block, after drain, after close and on a wrong handle. The initial opt-in does not cover playback.

- `scePadGetHandle`: [PS5 empty lookup before and after Init](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261014-004800.log#L18307-L18322) gives `0x80920008` for foreground user, type and index zero. [MIT duaLib](https://github.com/WujekFoliarz/duaLib/blob/03bad1bea2a36561b520846776f2a07ced6773e0/src/source/duaLib.cpp#L723-L739) returns the existing handle. Relift has one local tuple; verify other user, port and index errors and post-close lookup on hardware.
- `scePadGetTriggerEffectState`: [PS5 both-off request](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/src/probe/sections/base.c#L4897-L4901) followed by [an eight-byte zero result](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261014-004800.log#L1656-L1665). Only an accepted exact dual disable enables this state. The probe passes 64 as a third argument; the two-word ABI follows MIT duaLib line 900. Verify size semantics and live forces; SDL does not expose them, so every other command leaves readback unsupported.

- PS4 `sceAudioOutOutputs` success with two descriptors: one PS4 (`r2-state.log`, 2026-12-29, SHA-256 `dccfc4b7564782c92655dadb6aa1760e7bd0a37a19431f452b7f4bc609d1b972`) returned 512 for MAIN512 + BGM512 in either order, with equal updated timestamps. Both buffers were silent. [Kyty, MIT](https://github.com/InoriRus/Kyty/blob/4733b7e1c91b10554a52007903d74dc76c39a230/source/emulator/src/Audio.cpp#L242-L269) simulates delay without playing PCM. [fpPS4, LGPL-2.1](https://github.com/red-prig/fpPS4/blob/04cefd43e6fddd1ab033e7980cd356d14c964905/src/audio/ps4_libsceaudioout.pas#L804-L824) sequences scalar calls. [shadPS4, GPL-2.0-or-later](https://github.com/shadps4-emu/shadPS4/blob/d4d90f3e2d2ae4fe396c881f36c6590278020256/src/core/libraries/audio/audioout.cpp#L713-L763) waits for all ports and copies each buffer, but rejects duplicate handles where the console returned 512. Do both streams start on the same sample, and does a duplicate play the first block, the last, both mixed, or two sequential blocks? Compare isolated low-level impulses at different sample offsets on each port with separate reference captures, both descriptor orders and duplicate MAIN. Record synchronized stereo output, both stamps, returns and call intervals with each queue primed separately and both idle. Measure onset, gain and queue advance; equal stamps alone establish none of them.
- PS5 `libSceVoice` is partial. The public [obSCEne GT02/07/13/14 report](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261018-gt14-census.log) measured version-100 Init with application `0x10000000` and no callback: first call `0`, repeat `0x804e0802`. Default thread parameters, valid port creation and connection returned `0`; the second disconnect returned `0x804e0807`. Before successful Start, GetPortInfo returned `0x804e080a`, zeroed bytes 0–31 and preserved the following 32 sentinel bytes. The [GT13/14 source](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/src/probe/sections/wave2_checks.inc) called Start using a zero-argument probe after Init and got `0x804e0805`; this was not a valid-arena Start or an explicitly typed null-argument measurement. The report did not measure Start without Init, valid-arena Start after Init, callback delivery, post-Start port info, or peerless read/write.
- Both `voice-offline` and `sceVoiceStart` in `RELIFT_ORBIS_ASSUME` now preserve the normal cold `0x804e0801` before argument access. After Init, a fresh Start requires the entire arena to be readable and writable under either opt-in. These are local lifecycle and memory checks, not measured console results. `voice-offline` also suppresses callbacks with a warning and returns zero-byte transfers without touching the payload. [AnyPS5's compatibility implementation](https://github.com/boykopovar/AnyPS5/blob/7d93647d3863636a72a46a5bfcfe67002742a5ab/core/libs/prx/libSceVoice/Export.cpp) informs the ABI and return shapes, not console parity. No capture, playback, codec, or peers are created. On an authorized PS5, compare valid-arena Start in fresh processes with and without Init; record callback events, guard post-Start port info, and measure return codes, in/out counts, and payload bytes for separate read and write calls with no peer.

- The local pad reports a one-byte false remote flag by public implementation agreement, not a hardware measurement. Verify error precedence and the write span on hardware. Measure AudioOut2 ContextQueryMemory for `[3,36,0,2,256,1]` with a zero tail before accepting that allocation.
- Legacy `sceAudioOutInit` is partial: PS5 repeat `0x8026000e` rests on one [secondhand report](https://github.com/boykopovar/AnyPS5/blob/07f875cddafae1363592d1214f6f4483a786cd5b/docs/dev/debt/libSceAudioOut.md#L136), not a direct PS5 capture.
- Legacy `sceAudioOutOutputs` is partial on PS4 and PS5: one live port and one non-null PCM pointer, returning the port's frame count. Public references: [Kyty, MIT](https://github.com/InoriRus/Kyty/blob/4733b7e1c91b10554a52007903d74dc76c39a230/source/emulator/src/Audio.cpp#L476-L525), [fpPS4, LGPL-2.1](https://github.com/red-prig/fpPS4/blob/04cefd43e6fddd1ab033e7980cd356d14c964905/src/audio/ps4_libsceaudioout.pas#L114-L119) and [shadPS4, GPL-2.0-or-later](https://github.com/shadps4-emu/shadPS4/blob/d4d90f3e2d2ae4fe396c881f36c6590278020256/src/core/libraries/audio/audioout.cpp#L864-L969). One PS4 (2026-12-29, `a5-drain.log` SHA-256 `be81d995fb2c4421f8efe94ccbe6d3a0b01d435b2c328996805b3258a3807a7e`) returned 512 for scalar and single-descriptor null PCM on a 512-frame stereo S16 main port. An initial scalar drain left zero. After priming, both forms waited and updated the stamp; a batch drain immediately after a scalar drain also advanced it. Relift reuses the bounded host drain, without adding PCM. Compare timestamps with actual playback under varied queue depths to identify the completion event; a single capture does not establish that event, concurrent writes, first batch on a fresh handle or PS5 behavior. On the same PS4, `a5-batch.log` (SHA-256 `6e3250dd81451ad7585ae19df44fd445aa6c9766ea2c27ab14d76f2307df2a4a`) returned `0x80260005` for zero count with a readable descriptor containing either a live handle or −1. Relift returns that error without submitting PCM; null and unreadable zero-count pointers remain unmeasured. Two descriptors with the same handle returned 512, a bad second handle returned `0x80260003`, and mixed port types and grains returned `0x80260006`. In `r2-state.log` (hash below), a live MAIN512 followed by −1 with two readable stereo S16 buffers again returned `0x80260003` without advancing the main stamp. Relift rejects this case before submitting. Duplicate MAIN512 returned 512. MAIN512 and BGM512 in both orders returned 512 with matching updated stamps; opening BGM256 with MAIN512 live after closing BGM512 returned `0x80260005`. Successful pairs remain named stops: measure each queue and duplicate submission before assuming mixing or atomicity. Verify queued close, state writes, routing and pad gain separately.
- PS4 `sceAudioOutGetLastOutputTime` (`Ptlts326pds`) is partial. A live non-pad port returns zero and writes one u64: elapsed process microseconds, initially zero in relift. [Kyty, MIT](https://github.com/InoriRus/Kyty/blob/4733b7e1c91b10554a52007903d74dc76c39a230/source/emulator/src/Audio.cpp#L242-L269), [fpPS4, LGPL-2.1](https://github.com/red-prig/fpPS4/blob/04cefd43e6fddd1ab033e7980cd356d14c964905/src/audio/ps4_libsceaudioout.pas#L804-L848) and [shadPS4, GPL-2.0-or-later](https://github.com/shadps4-emu/shadPS4/blob/d4d90f3e2d2ae4fe396c881f36c6590278020256/src/core/libraries/audio/audioout.cpp#L662-L699) agree on the process clock or query shape. On one PS4 (2026-12-29, `a5-stamp.log` SHA-256 `0dfae517b35e25e4d41bc0ad3a19616148c8494d68302468a12b3d4281779c87`), the first main stereo 512-frame scalar send took 7 µs and left zero. The next 15 scalar and batch sends stamped after waiting, 5–7 µs before return. The stamp survived idle; reopening a different handle gave zero. Relift still resets on open. Handle `20000006` reused by `a5-batch.log` (`6e3250dd81451ad7585ae19df44fd445aa6c9766ea2c27ab14d76f2307df2a4a`) instead retained `17239235583` from `a5-drain.log` (`be81d995fb2c4421f8efe94ccbe6d3a0b01d435b2c328996805b3258a3807a7e`). A duplicate batch and a null batch on a drained port also showed new stamps without a long wait. Call form and handle history differ: compare a first batch on a never-used handle with a first scalar on a reused handle. Do not generalize zero to every nonblocking send. On the same PS4, `a5-closed.log` (SHA-256 `7763c0dd54ab1ee1b5839e0515b3587f33cd5d99a74ecb849802d32e770618b0`) returned `0x80260001` immediately after closing an unused main stereo S16 512-frame port and `0x80260003` for handle −1. Both left the writable eight-byte timestamp untouched. Relift forgets closed status on slot reuse or reset. Verify other grains, closed ports after playback, never-issued slots, pad and pointer failures separately.
- PS5 `sceAudioOutGetPortState` requires exact opt-in for an initial MAIN512 S16 port. [Observed bytes and discarded return](runtime/guests/orbis/AUDIO.md#legacy-output) do not establish success, route changes or playback state. Capture the result and a second fill before enabling it by default.
- PS4 `sceAudioOutGetPortState` and `sceAudioOutGetSystemState` remain partial. After initialization on one PS4 (`r2-state.log`, 2026-12-29, SHA-256 `dccfc4b7564782c92655dadb6aa1760e7bd0a37a19431f452b7f4bc609d1b972`), a live stereo S16 MAIN512 returned `83 00 02`, preserved byte 3, wrote `ff ff 03` and nine zeros, preserving bytes 16–31 under both fills. The system query with this one silent port wrote only `00 00 8c c2` before and after silent output. Both returned zero. Relift uses this local route and silence baseline with 32 writable bytes, not a general loudness meter. A null system destination or null destination on that main port returned `0x80260004`; handle −1 with writable output returned `0x80260003` without changing it. Measure other routes, levels, non-silence, concurrency, record bounds, and error precedence before broadening either query.
- PS4 `sceAudioOutSetMixLevelPadSpk` (`wVwPU50pS1c`): submit a fixed pad signal with and without main mixing; record both routes and return values at zero, unity and range boundaries.
- PS5 `libSceContentSearch`: the [exact GT05 probe](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/src/probe/sections/wave2_checks.inc#L6172-L6204) and [PS5 12.40 result](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261018-gt14-census.log#L2700-L2702) show `sceContentSearchInit` rejecting a readable 64-byte all-`0xc7` buffer with `0x809d1003` and preserving all bytes. This measured refusal does not activate a session. Separately, the exact `sceContentSearchInit` opt-in infers a process-local start for an aligned readable eight-byte record holding a nonzero multiple of 16 KiB. `sceContentSearchTerm` needs its own opt-in and an inferred active session; neither call performs a search. Measure NULL, a typed valid record, repeated calls, and cold and active Term, including record writes and status changes.
- PS5 startup assumptions in `RELIFT_ORBIS_ASSUME`:
  - `SysmoduleFirstLoad`: an initially unloaded status-only row may acquire a counted local reference, with one warning per module. It does not load code or extend the bundled-start path. The [sysmodule census](docs/reference/orbis-sysmodule-census.md) distinguishes the measured status reports from the first-load sweep. On a console, test each candidate in a fresh process: record initial status, first and repeated loads, balanced unloads, and the status after each transition.
  - `sceNpEntitlementAccessInitialize`: infers zero for two disjoint, readable and writable 32-byte zero buffers. It leaves both buffers untouched and does not grant entitlements or start network services. Measure the return value and both guarded records with an independent typed caller, including repeated calls, aliasing and nonzero input bytes.
  - `sceNpGetAccountCountryA`: leaves the existing all-zero refusal unchanged. The exact opt-in infers signed-out `0x80550006` only for the local user and a non-null output with at least one writable byte. It writes nothing. Use a typed call on a signed-out console to measure the return and guarded output, including wrong-user, null, and inaccessible output cases.
  - ContentDelete: the [obSCEne probe](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/src/probe/sections/wave2_checks.inc#L4308-L4427) and [PS5 12.40 trace](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261018-gt14-census.log#L2574-L2587) cover the cold null/zero refusals and the populated four-word initial call and repeat. Relift retains that path without an opt-in. The separate `sceContentDeleteInitialize` opt-in infers a local start for an aligned readable 48-byte record with `0x4000` in its second word. `sceContentDeleteTerminate` needs its own opt-in to clear the active state. Measure that 48-byte shape and cold, active and repeated termination, with guarded record and workspace bytes. No files are deleted.
  - `sceContentExportInit2`, `sceContentExportTerm`, `sceGameLiveStreamingInitialize`, `sceGameLiveStreamingTerminate`, `sceSharePlayInitialize`, and `sceSharePlayTerminate` each need their own opt-in. They infer a start/stop pair only. Export accepts an aligned readable 48-byte record with executable alloc/free addresses and zero final two words, without invoking callbacks. Streaming accepts `0x4000`; SharePlay accepts `(NULL, 0)` or a readable and writable buffer of at least `0x1800` bytes. Verify exact typed options and sizes, repeat and cold-stop return values, guarded memory, callback execution, and service status on a console. No export, stream, or SharePlay peer is created.
  - The inferred content, streaming and SharePlay shapes come from authored fixtures and public emulator ABI hints, not console results. [AnyPS5 d665cd2956 (GPL-2.0)](https://github.com/boykopovar/AnyPS5/tree/d665cd2956/core/libs/prx) is a facts-only reference, not imported code. The obSCEne measurements above are from a [MIT](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/LICENSE-MIT) / [Apache-2.0](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/LICENSE-APACHE) project. Local warnings and host tests are not console measurements.
- PS4 `sceAudioOutOpenEx` (`qLpSK75lXI4`): first establish a typed caller, then compare its guarded default main-port request with legacy Open, including changed bytes, first submit and close. Do not infer the signature from a stub.
- PS5 `libSceJson2` `Value::set(ValueType)`: the [exact NID probe](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/src/probe/sections/layout.c#L3586-L3588) and [PS5 12.40 byte trace](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261014-004800.log#L8168-L8247) cover enum values 0–4 on a freshly constructed null `Value`. The probe used a pointer-return cast and did not establish a return ABI. The exact `_ZN3sce4Json5Value3setENS0_9ValueTypeE` opt-in replays only the observed scalar object writes and preserves the caller's return register. Type 5–7 allocated storage in the console trace and remain named stops, as do replacing non-null values, other overloads, and container operations. Measure return-register use with a typed caller, and measure allocation, frees and object bytes before adding these transitions.
- PS5 `libSceErrorDialog`: two PS5 12.40 observations ([first](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261018-gt14-census.log#L565-L570), [second](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261014-004800.log#L288-L302)) support the Open refusal and idle return sequence for the [checked 16-byte record](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/src/probe/sections/wave1_checks.inc#L1172-L1240). Other records, duplicates and cold or reordered transitions stay named; no dialog is displayed and OpenDetail is not modeled. Probe fresh-state errors, record-size precedence and real UI behavior independently before extending it.
- PS5 `libSceShare`: the [obSCEne PS5 12.40 source](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/src/probe/sections/os.c#L3885-L4098) and [report](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261013-172400.log#L9306-L9370) measured `Initialize(0x20000, 700, 0x1fff)` returning `0`, then `0x8196000d` twice after loading three system modules. The first 48-byte callback registration returned `0` and preserved the record; duplicate registration and no-argument unregistration returned `0x81960002`, followed by Terminate returning `0`. Neither callback ran in the roughly two-second trace. The `share-offline` entry in `RELIFT_ORBIS_ASSUME` allows a process-local model of that sequence without actual system-module initialization or callback delivery and logs a warning. Other startup arguments and lifecycle transitions, Share Play and peers remain unsupported. The separately inferred capture and permission calls below reuse the same opt-in. Probe the exact two-repeat sequence and independent first register, unregister and termination paths in fresh console processes before generalizing it.
- PS5 `libSceWebBrowserDialog`: the [obSCEne PS5 12.40 report](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261018-gt14-census.log#L586-L596) supports idle initialization (`0`, then `0x80b80004`) and the initialized `Open(NULL)` refusal (`0x80b8000d`). Other Open paths, teardown, Close and GetResult remain unsupported; no browser, URL or network behavior is modeled. The reported status changed from 0 to 1, but the [probe](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/src/probe/sections/wave1_checks.inc#L1604-L1628) did not log the selected export, and its NID fallback names GetEvent. Measure UpdateStatus with a verified export route, and guard any future Open or result records.
- PS5 `sceNpGameIntentInitialize(NULL)`: the [obSCEne PS5 12.40 GT census](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261018-gt-census.log#L820-L823) returned `0x80553804` before successful initialization. Relift preserves the existing size-only first initialization; null after initialization, repeat initialization, teardown and intent delivery remain unverified.
- **SigninDialog:** [PS5 12.40 status trace](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261014-004800.log#L6197-L6211) shows `GetStatus` values `0, 1, 0, 1`, but the [probe](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/src/probe/sections/os.c#L2703-L2775) tries distinct `GetStatus` NIDs and does not log which export it called. Measure the canonical `2m077aeC+PA` specifically before and after NULL Initialize and Terminate. Bind and call Open with NULL and a typed, guarded options record; measure its return, status and record writes. The printed Close value is `not-possible`, not a call result.
- **WebBrowserDialog:** [PS5 12.40](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261018-gt14-census.log#L586-L596) covers Initialize and initialized `Open(NULL)` already. Measure UpdateStatus using its exact NID, not the probe's GetEvent fallback. Bind Close, GetResult and Terminate independently in cold and initialized idle states, with return codes and guarded result bytes. Establish the typed non-null Open record before probing it offline.
- **NpGameIntent:** the [PS5 12.40 census](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261018-gt-census.log#L2327-L2334) did not bind the lifecycle or delivery exports in that arm. Measure repeat Initialize with the exact size-only 0x28 record and NULL after successful initialization. Record empty ReceiveIntent and Terminate returns on exact bindings before and after Init, including output bytes; property reads need a real, identified intent and a guarded typed output.
- **Share:** `sceShareFeaturePermit` and `sceShareFeatureProhibit` assume success for a nonzero 32-bit mask after startup and keep only a process-local prohibition mask. `sceShareCaptureScreenshot` assumes `0x81960007` and writes only a 32-bit `-1` if given a writable request-ID pointer; it does not read the parameters or create media or callbacks. All three require `share-offline` and individually warn once. These are inferences, not measurements; [FeaturePermit did not bind](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261018-gt14-census.log#L2811-L2814). Probe typed, exact bindings before and after initialization, test nonzero and zero masks and policy transitions, and record denied capture returns, guarded request-ID writes and any side effects. Separately measure first registration, unregistration and Terminate in fresh processes; the short startup trace does not establish that callbacks are never delivered.
- **NpTrophy2:** `sceNpTrophy2RegisterContext` still stops without an opt-in. The exact API name in `RELIFT_ORBIS_ASSUME` retains the unverified `0x8055060a` refusal (PS4 emulator precedent, not a measured PS5 error). The separate `trophy2-offline-registration` token takes precedence and assumes idempotent local success only for a live local default-label context, live handle, zero options and a validated catalog. [PS5 hardware census](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261014-004800.log#L19266-L19269) could not resolve registration. Measure signed-out first and repeated registration, stale IDs, nonzero options and missing data on hardware.
  - Only a single loose `sce_sys/trophyN/trophyNN` directory (decimal digits), plain `tropconf.json` and 1–64 `tropmeta_*.json` records (at most 1 MiB each) are supported. [Public catalog fields](https://github.com/carlchina/PkgViewerMac/blob/aaf141aa3c91bb48683d155bc3c49e08ca2228ff/Sources/Core/Trophy.swift#L384-L423) do not establish a console ABI. Require matching communication ID, set version, revision and 1–1024 unique decimal IDs (1–10 digits, signed 32-bit range). Parsed objects allow 32 distinct unescaped keys; identifiers and grades are bounded ASCII tokens. Missing, ambiguous, malformed or unsupported inputs retain the assumed refusal. No pack, signed or encrypted data support.
  - The catalog lives until context destruction or reset and reloads on restart. All awards remain locked. No UDS statistics, rule evaluation, unlocks, persistence of progress, PSN sync or callbacks. `sceNpTrophy2AbortHandle`, `sceNpTrophy2GetGameInfo` and `sceNpTrophy2GetTrophyInfo` still stop by name, including after registration: their contracts are unverified.
- **NpWebApi2:** Exact-name opt-ins for `sceNpWebApi2PushEventCreatePushContext` and `sceNpWebApi2SendRequest` warn once and assume `0x80553406` for a live local user context with non-null output, or `0x80553407` for a live, non-aborted local request, respectively. No push context is created, output is unchanged and no request payload is read or sent. These are assumptions based on offline emulator refusals, not PS5 measurements. Measure both exact exports with signed-out live contexts and guarded outputs, including null output, stale IDs, aborted requests and the timing of the refusal relative to buffer access. The cited GPL emulator implementations are precedent only; no implementation code is incorporated.
- **SharePlay:** [PS5 12.40 GT09](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261018-gt14-census.log#L2784-L2786) loaded module `0x10f` but did not bind Initialize. Measure exact Initialize with an authored, guarded options/heap record and typed Terminate before and after it; record actual state changes and output writes without peers.
- **Party, Presence, PlayerInvitationDialog:** reviewed sources lack a bound, typed offline startup call. For Party, record cold/initialized calls and a peerless query return plus guarded output; for Presence, bind the queried offline status export and record the real signed-out return and write span; for PlayerInvitationDialog, measure bound Initialize/Terminate and idle status, then guarded NULL Open/GetResult refusals. Do not infer a party, signed-out result or canceled invitation from another library.
- Missing: One local user and scripted pad, legacy 48 kHz mono/stereo PCM, and some offline service lifecycles are modeled. Additional users, full physical pad state, surround, AudioOut2, and network transport are not implemented. Build-time companion binding is not arbitrary runtime module loading.
- Why: Applications that go beyond the synthetic startup, pad and PCM paths can stop or observe a deliberately limited service.
- Where: `runtime/guests/orbis/pad.c`, `runtime/guests/orbis/audio_out.c`, `runtime/guests/orbis/user_service.c`, `guests/orbis/stage/`.
- Read first: `docs/coverage/ps5/audio-notes.md`, `docs/coverage/ps5/formats-notes.md` and `docs/coverage/ps5/notes.tsv`.
- Verify: For each added operation, check output bytes, lifecycle, unsupported cases and isolation between users, ports or modules. Record what has a public native answer and what remains synthetic.

#### PS5 JSON2 allocated values and containers (unverified)

- **`Value::set(ValueType)` tags 5–7 and string lifetime:** the [obSCEne PS5 12.40 report](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261014-004800.log#L8228-L8335) shows pointer-backed values at object offset 16 for tags 5–7. `String::String(const char*)` writes a pointer at offset 0 for both the alphabet and empty inputs and preserves the rest of the guarded object. The alphabet `String::~String()` zeroes that pointer and reports two frees; a distinct `Value` holding a copied string reports three. The report has no per-call allocation order, sizes, third callback arguments or freed-pointer identities for these arms; the [probe source](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/src/probe/sections/layout.c#L3801-L3935) alone is not a completed event trace. Repeat with the program's allocator callbacks, logging each allocation size, third argument, returned block and guarded initialized bytes, then each free in order. Include empty input, failure at each allocation, destruction, overwrite and aliasing controls. Do not reuse console pointers, invent heap objects or substitute host allocation.
- **Other exact container exports:** the [PS5 12.40 class census](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261014-004800.log#L5988-L5996) did not bind `Object` default construction/destruction or `String` default construction. Measure those bindings separately from the C-string overload. Measure copy, assignment, clear, append, indexing, references, parsing and serialization with typed calls, guarded object bytes and their allocation/free sequences before adding behavior; the scalar byte trace establishes none of those operations.

### PlayStation Portable (`psp`)

#### Guest CLI, imports and kernel scheduling (large; partial conformance and timing unverified)

- Missing: Readers cover clear EBOOT.PBP payloads, PARAM.SFO, ELF, PRX and UMD; one Allegrex ELF/PRX can already run through the guest crate and HLE runtime, but no top-level PSP stage is registered. Module services, message pipes, mailboxes, pool allocators, VTimers and interrupts other than vblank are incomplete or absent.
- Why: A single running module does not establish the normal application workflow or the kernel behavior needed by multi-module and asynchronous programs.
- Where: `guests/psp/formats/`, `guests/psp/guest/`, `runtime/guests/psp/kernel.c`, `relift/src/guests.rs`.
- Read first: `guests/psp/STATE.md`, `docs/coverage/psp/imports.tsv` and `docs/coverage/psp/notes.tsv`.
- Verify: Add CLI coverage for a single authored module first; then add one syscall family at a time with pspautotests or authored traces for argument errors, wakeup order and timing.

#### GE and audio (large; no hardware parity baseline)

- Missing: The existing display path presents a guest framebuffer and the pad has scripted input. It does not execute GE command lists or implement PSP audio.
- Why: Framebuffer output alone does not establish accelerated drawing or sound.
- Where: `runtime/guests/psp/display.c`, `runtime/guests/psp/hle.c`, `docs/coverage/psp/areas.tsv`.
- Verify: Use separate synthetic probes for one GE draw and a timed audio queue; assert pixels, completion and accepted sample counts independently.

### Sinclair QL (`ql`)

#### QDOS boot and media-backed runtime (large; CPU timing gaps need hardware)

- Missing: QLay Microdrive, QL5A/QL5B floppy, QDOS header, job and ROM readers exist, with synthetic media writing. No QL runtime or guest runs, and writing back into existing media is not implemented.
- Why: QDOS jobs need the 68008 memory map, system calls and device behavior; a synthetic image writer is not persistence.
- Where: `guests/ql/formats/`, `guests/ql/tools/`, `cpus/m68k/`.
- Read first: `docs/coverage/ql/notes.tsv` for the remaining 68008 timing probes.
- Verify: Boot a small authored job through a minimal runtime and check a known QDOS result and deterministic media state. Measure the unverified SR/CCR, divide, TAS and interrupt-acknowledge timings separately.

### SAM Coupé (`samcoupe`)

#### Z80 guest and raster-time video (large; oracle comparisons, no hardware color measurements)

- Missing: Disk and SBT inspection and machine/video components exist, but there is no runnable guest. The renderer samples final register and memory state rather than rendering mid-frame border, palette and mode changes.
- Why: A static screen can match SimCoupe even when raster effects visibly differ.
- Where: `guests/samcoupe/formats/`, `runtime/guests/samcoupe/sam.c`, `runtime/guests/samcoupe/video.c`, `cpus/z80/`.
- Read first: `docs/coverage/samcoupe/notes.tsv` and `check/oracle/simcoupe/README.md`.
- Verify: Build an authored program that toggles the border and palette on known scanlines. Keep the static screen comparisons and add pixel and timing assertions for the raster changes.

### Sega Saturn (`saturn`)

#### SH-2 boot stage and machine scheduling (large; no runnable baseline)

- Missing: ISO, BIN/CUE and raw sectors are read, including IP.BIN and ISO 9660; CHD is not read. The SH-2 frontend and memory, bus, SCU, SMPC and VDP2 code exist, but no guest build stage ties them together.
- Why: A first-read file and device unit tests do not prove reset, boot or coordinated execution of the two CPUs.
- Where: `guests/saturn/formats/`, `cpus/sh/`, `runtime/guests/saturn/`, `relift/src/guests.rs`.
- Read first: `guests/saturn/README.md` and `docs/coverage/saturn/areas.tsv`.
- Verify: Stage an authored disc and lift its first program. Check one CPU communicating with the other through the machine bus, with deterministic interrupt delivery, before expanding display and audio.

### Sega CD / Mega-CD (`segacd`)

#### Disc program discovery and device behavior (large; synthetic end-to-end coverage)

- Missing: The native CLI stage imports ISO, BIN, CUE and CHD discs and requires a user-supplied BIOS. It lifts the main and sub BIOS and the declared disc system program, not a general solution for code loaded later. Synthetic fixtures cover boot through pixels, sound, input, disc calls and backup RAM. CDC read-error reporting and exact CD-DA filter behavior remain incomplete. Mods and packaged output are not supported by the stage.
- Why: A known boot program does not establish dispatch to subsequently loaded code or exact optical and audio behavior.
- Where: `guests/segacd/stage/`, `guests/segacd/analyze/`, `runtime/guests/segacd/cdc.c`, `runtime/guests/segacd/cdda.c`.
- Read first: `docs/coverage/segacd/notes.tsv` and `relift/tests/e2e_segacd.rs`.
- Verify: Extend the synthetic disc with a statically discoverable load and call after boot; retain a stop for an unknown target. Test CDC error bits and CD-DA separately using independent documented or measured answers.

#### Cartridge BIOS calls: limits of authored media

- `BRMDEL` and `BRMFORMAT` check one allocated block and a successful lookup before removal. Their disposable volume does not exercise other files, power loss or recovery. `CDBSTAT` must supply a fresh pointer to a live block; neither this nor `DRVOPEN` measures mechanical motion. `FDRSET` checks the settled software volume at the master limit, not the audio waveform.

- `SCDREAD`, `SCDPQ` and `SCDPQL`: Mega-CD BIOS Manual §3-S pp. 27–28 calls the returned A0 the buffer pointer; the community header `lib/sub/bios.def.h` says it points to the next buffer. Record both possibilities by firmware revision. Conflicting results on two successful `SCDPQL` reads are not evidence for either convention.

- `SCDINIT` checks selection of a second work area, not every byte of internal layout. `SCDSTART` mode zero and `SCDSTOP` must leave both queues empty after draining while the ring changes tracks. The stand-in reports overflow from ring movement; it cannot establish FIFO depth, overflow timing, packet order or physical error correction.
- `SCDSTAT` and `SCDSTOP`: the authored planes isolate a Q checksum error, damaged R–W packs and a full unread pack queue. To distinguish physical decoder correction from errors passed on to the BIOS, compare a drive capture of the same disc with the bytes presented at the subcode ring. Measure interrupt latency and dropped packets separately: a full software queue does not establish a drive overrun.

- `MSCPLAY`, `MSCPLAY1`, `MSCPLAYR`, `MSCPLAYT`, `MSCPAUSEON`, `MSCPAUSEOFF`, `MSCSTOP`, `FDRSET` and `FDRCHG`: track position and volume registers do not measure audible CD-DA output. An independent audio capture is missing.
- `DRVINIT`, `DRVOPEN`, `MSCSEEK`, `MSCSEEKT`, `MSCSEEK1` and `ROMSEEK`: the cartridge positioning checks first need a held position at 00:03:27–30, outside the requested window. A setup failure is not a verdict on the requested seek or playback. Emulated frame windows cannot establish physical tray travel or seek latency without a measured drive trace.
- `ROMREAD` verifies four transfers and another ready header before stopping, not indefinite playback. `ROMREADN` checks counts two and one; `ROMREADE` checks inclusive ends 18 and 19 at the same start. Neither tests every count or endpoint. Busy throughout an ACK comparison leaves the result inconclusive.
- `ROMREAD`, `ROMREADN`, `ROMREADE`, `CDCSTART`, `CDCSTOP`, `CDCSTAT`, `CDCREAD`, `CDCTRN` and `CDCACK`: the raw tail contains test sentinels, not physical parity. An unreadable held header before ACK is inconclusive. A ready-only matched return with the correct clear carry is indistinguishable from a ready reply; require the empty transition as well. Known sector bytes and transfer guards do not establish real error correction. That needs independently observed damaged-sector input and correction results.
- `CBTCHKDISC` and `CBTCHKSTAT`: a cartridge with an authored data track cannot demonstrate original disc security checks or the Mode 2 boot handoff. Those require an intact original disc, matching firmware and an observed handoff.
- `MSCSCANFF`, `MSCSCANFR` and `MSCSCANOFF`: the authored test compares sector motion to the model’s 30-sector step and checks both restore states. Actual scan stride and the delay before playback or pause resumes require a timed drive trace.
- `ROMPAUSEON` and `ROMPAUSEOFF`: a held drive position and consecutive transfers do not establish the amount of data buffered by a physical decoder. Compare header and host-transfer timing around the pause on a real drive.
- `CDBPAUSE`: the model reloads the TOC after STOP. A return to the first track is not a spindle measurement. Compare motor state and the time to resume at two programmed pause limits on hardware.
- `CDBTOCWRITE`: the public description names an end marker but does not give its numeric value. Reading an actual TOC with `CDBTOCREAD` does not establish the write format.

#### Sega CD BIOS contracts still missing evidence

- `CDBTOCWRITE` needs a documented numeric terminator for the time table, not a guess from a read result. `CDCSETMODE` needs a revision list, the supported mode bits and their observable decoder effects.
- `WAITVSYNC` needs the event that releases the wait and its interrupt prerequisites. `EXVEC_LEVEL7` needs a documented source that can assert this interrupt on the Sub CPU; calling the stub directly cannot prove delivery.
- `mode-2-ip` and `mode-2-sp` need an intact compatible original disc and matching firmware. Observe Main entering the initial program and Sub entering the disc module separately. A menu or a completed transfer is not either handoff.
- `CBTCHKDISC` needs a guarded, accepted boot-check request on suitable original media. `CBTCHKSTAT` needs the corresponding busy-to-complete transition and independently known disc type. An unbootable authored track is not positive boot evidence.
- `BIOS_ENTRY` and `BIOS_RESET` need independently specified cold and warm entry state, including which RAM state must survive and where control goes next. `BIOS_INIT` needs the documented initialized device and RAM state. `BIOS_INIT_SP` needs the Sub release and acknowledgement sequence. `BIOS_SEGA_LOGO` needs a specified completion condition and register or display effects independent of a generic boot screen.
- `BIOS_UK_COMM_CDINFO` and `BIOS_UK_COMMFLAGS_RELATED` need register and mailbox conventions: which side produces the disc information, which fields are valid, and the flag ownership, acknowledgement and clearing rules. A return alone is not a result.

#### Sega CD non-BIOS hardware and input gaps

These are the open device rows, not BIOS calls. A model that can return a status code does not, by itself, establish when the drive sends it. No subcode row is open in this inventory.

| Table | Row | Blocker | Exact observation or input needed |
|---|---|---|---|
| `commands` | `cmd:0x8` | Console | Record scan-forward sector position and the full checked response on successive 75 Hz drive ticks, beginning at command receipt. Include data and audio tracks, a track crossing, lead-out and transition back to play or pause. The current fixed-sector step is a model, not a measured speed. |
| `commands` | `cmd:0x9` | Console | Record the same fields while scanning backward, including first tick, a backward track crossing, lead-in clamp and transition back to play or pause. Verify reverse independently rather than negating the forward trace. |
| `commands` | `cmd:0xa` | Console | Send the host CDD track-skip packet with positive, negative and zero parameters. Record actual radial/sector displacement and response on each tick through completion. The mechanism-controller jump command in the JVC manual is a different interface. |
| `commands` | `status:0x8` | Console | Capture which drive fault emits Functional Error, the complete checked response before and after the fault, and the recovery path. Distinguish it from checksum, command error, no-disc and disc-end reports. |
| `commands` | `status:0xf` | Console | Identify the actual diagnostic entry or response that emits Test, then capture the full checked packet, whether it persists, and the transition out. Do not assume a trigger from an unused command number. |
| `modes` | `asic.busy` | Console | Sweep a Sub CPU Word RAM write one clock at a time across the five clocks of a dot and across the line start. Change map, stamp, image and each of the four trace-vector words independently; record the first changed pixel, busy clear and level-1 IRQ. |
| `modes` | `cdda.deemphasis` | Console | Feed a known stereo impulse and step at every DEF setting; record converter input clocks and framed samples with the analog output on a board with a named DAC. The nominal 50/15 µs curve is implemented; exact filter taps, rounding and state on switching remain unknown. |
| `modes` | `cdda.rate` | Console | With drive input timing unchanged, toggle the rate bit and compare clocked input, DAC interpolation and output impulse/step response before and after this transition. Phase or filter effects must not be mistaken for doubled transport speed. |
| `registers` | `cdc:0xc` | Correction source | Need sync/length fault and post-P/Q correction outcomes for typed sectors, including corrected and uncorrectable cases. Read CRCOK and the other STAT0 flags after each block. A mismatched raw EDC alone cannot tell how the hardware's corrected input looked. |
| `registers` | `cdc:0xd` | Correction source | Need independent post-correction C2 erasure information for each header/subheader byte, plus known unaffected and erased cases on the same sector. Compare the resulting STAT1 byte; ordinary disc images lack these flags. |
| `registers` | `cdc:0xe` | Correction source | Need a source with C2/decoder correction outcomes, then a register trace varying NOCOR and DECEN over data Mode 1, Mode 2/XA forms and an error case. Record STAT2's decoded mode and form bits; previewing raw sector bytes is not a full corrected decode. |

Read the [Mega-CD hardware manual](https://segaretro.org/images/5/51/Mega-CD_Hardware_Manual.pdf), [JVC X’Eye Technical Manual](https://consolemods.org/wiki/images/b/b0/JVC_X%27Eye_Technical_Manual.pdf), and the Sanyo LC8950/LC8951 Design Manual §§11.13–11.14 and appendix E, cited in `docs/coverage/segacd/notes.tsv`. Keep hardware observations and media that carries erasure/correction data distinct from synthetic test input.

### SNES / Super Famicom (`snes`)

#### First runnable cartridge (large; no runnable baseline)

- Missing: The `.sfc` and `.smc` readers identify cartridge maps and enhancement chips, and 65C816 discovery follows vectors and control flow. The 65C816 and SPC700 CPU crates exist, but no SNES machine or CLI stage connects them to a cartridge, PPU or audio DSP. Recognizing enhancement chips is not support for executing them.
- Why: Cartridge maps and CPU lifting alone cannot reproduce frame and sound behavior or interactions between the processors.
- Where: `guests/snes/formats/`, `guests/snes/analyze/`, `cpus/w65c816/`, `cpus/spc700/`.
- Read first: `guests/snes/README.md` and `docs/coverage/snes/areas.tsv`.
- Verify: Use a plain authored LoROM cartridge for reset, interrupt and memory tests. Add PPU and audio fixtures after CPU and device ordering is testable; leave enhancement boards as separate work.

### Symbian OS (first device: Nokia N-Gage) (`symbian`)

#### First EKA1 ARM application (large; no runnable baseline)

- Missing: EKA1 E32 images, pre-9.1 SIS installers and extracted drive trees are inspected. EKA2 and SISX are refused explicitly. There is no runnable N-Gage guest or Symbian kernel/runtime path for the loaded image.
- Why: Parsed imports, relocations and drive files do not execute the application or implement the services it calls.
- Where: `guests/symbian/formats/`, `cpus/arm32/`, `docs/coverage/symbian/e32.tsv`.
- Read first: `docs/coverage/symbian/notes.tsv` for how non-ARM CPU IDs and companion data are handled.
- Verify: Lift one authored ARMv4T E32 image and check relocation readback, one supported import, exit and a named unsupported-import stop. Keep EKA2/SISX refusal tests separate.

### TI calculators (`ticalc`)

#### First linked calculator program (large; device-level evidence only)

- Missing: The link-file tools inspect Z80 and 68k variables, flash files and ROM dumps; they distinguish formats such as Z80 and eZ80 assembly. Device models and analysis exist, but no guest build stage connects one model's executable format, lifter and machine. Format identification is not eZ80 execution support.
- Why: A program's load address and ASIC registers need to agree before a keypad, LCD or timer interaction can run end to end.
- Where: `guests/ticalc/formats/`, `guests/ticalc/analyze/`, `runtime/guests/ticalc/`.
- Read first: `guests/ticalc/README.md` and the TI Link Protocol Guide and WikiTI references named there.
- Verify: Start with one model and an authored assembly variable. Check its load address, a scripted key, a timer interrupt and the LCD bytes before adding another CPU family.

### TRS-80 (`trs80`)

#### Program loading and timed media (large; oracle timing, hardware gaps remain)

- Missing: CMD, CAS, JV1, JV3 and DMK readers and machine, cassette and video models exist, but there is no build stage. Level I cassette checksum handling is best effort, and disk controller timing is not hardware-proven by the synthetic MAME comparisons.
- Why: Program loading, media timing and CPU I/O must work together; sector and status tests in isolation do not prove boot.
- Where: `guests/trs80/formats/`, `runtime/guests/trs80/`, `runtime/chips/wd/`, `cpus/z80/`.
- Read first: `docs/coverage/trs80/notes.tsv`.
- Verify: Lift an authored CMD first, then add synthetic cassette and floppy fixtures that check data and status/IRQ timing; compare disputed timing against a hardware capture separately.

### Virtual Boy (`vb`)

#### VIP rendering and pad input (large; headless synthetic baseline, hardware unverified)

- Missing: `.vb` cartridges import and lift to a desktop headless program. The VIP exposes interrupt and status registers on a stand-in frame schedule but draws nothing; no window or live pad input is wired. VSU audio and cartridge RAM persistence already have synthetic tests.
- Why: Audio and a running CPU do not verify stereo graphics or the pad's serial read and interrupt behavior.
- Where: `guests/vb/stage/`, `runtime/guests/vb/vb.c`, `runtime/guests/vb/vbrun.c`, `relift/tests/e2e_vb.rs`.
- Read first: `docs/coverage/vb/notes.tsv`.
- Verify: Add an authored cartridge with independent left/right patterns and known VIP busy and interrupt transitions. Add a scripted button fixture that checks pad read completion and interrupt timing.

#### V810 and VSU timing (medium per family; needs hardware recordings)

- Missing: Timing and sound have Mednafen comparisons, not hardware captures. Wait-control readback does not charge distinct wait settings; stores, LDSR and several VSU details have unresolved reference differences.
- Why: Small timing differences can change register-driven sound or interrupt order without producing a CPU correctness failure.
- Where: `cpus/v810/timing.tsv`, `runtime/guests/vb/vsu.c`, `docs/coverage/vb/notes.tsv`.
- Read first: `check/oracle/vb-timing/README.md`.
- Verify: Resolve each disputed case with an authored hardware probe and compare the captured clock or sample sequence independently of the existing oracle results.

### Vectrex (`vectrex`)

#### Analog beam and audio fidelity (medium per device; synthetic and emulator evidence)

- Missing: Plain and PB6-banked `.vec` cartridges run as native or WASI programs, with synthetic Linux, Wasmtime and Chromium checks. An optional user-supplied system ROM is lifted; without it, transfers to ROM stop by name. These runs do not establish physical beam output or hardware audio fidelity.
- Why: Glow, Sharp and Phosphor presentation styles are separate from whether VIA and beam timing produce the right vectors.
- Where: `runtime/guests/vectrex/beam.c`, `runtime/guests/vectrex/ay.c`, `relift/tests/e2e_vectrex.rs`.
- Read first: `guests/vectrex/README.md` and `check/oracle/vectrex/README.md`.
- Verify: Extend synthetic beam and sound cases with timed VIA changes and independent captures. Assert vector geometry and audio samples before comparing presentation styles.

### PlayStation Vita (`vita`)

#### Beyond framebuffer, local files and scripted input (large; synthetic and SDK fixture coverage)

- Missing: Clear SELF/ELF and app trees can enter the ARM/Thumb-2 CLI path. The runtime has a framebuffer, scripted pad and touch, and scoped `app0:`, `ux0:data` and `savedata0:` access, in addition to basic kernel services; this is not a full GPU or filesystem implementation. Unsupported imports still stop by name.
- Why: Simple sample output and file access do not establish accelerated rendering, general mount semantics or physical-device behavior.
- Where: `guests/vita/stage/`, `runtime/guests/vita/display.c`, `runtime/guests/vita/fs.c`, `runtime/guests/vita/ctrl.c`, `runtime/guests/vita/imports.c`.
- Read first: `docs/coverage/vita/imports.tsv` and `relift/tests/e2e_vita.rs`.
- Verify: Retain the framebuffer, input and scoped-file sample checks; add one new service at a time with known outputs, unknown-import diagnostics and explicit mount boundary tests.

### Windows 3.x (16-bit) (`win16`)

#### NE execution and first Win16 imports (large; no runnable baseline)

- Missing: The NE reader understands segments, relocations, entries, names, imports and resources. Several image resources retain raw pixels. There is no segmented guest lift/run path or Win16 KERNEL, USER and GDI runtime.
- Why: Parsing an NE does not resolve its far pointers and imported calls at execution time.
- Where: `guests/win16/formats/`, `cpus/x86/`, `docs/coverage/win16/kernel.tsv`.
- Read first: `docs/coverage/win16/notes.tsv` and `docs/coverage/win16/formats.tsv`.
- Verify: Use an authored NE with a far relocation and an ordinal import; validate its return value and exit before adding window messages or graphics.

### Windows CE and Windows Mobile (`wince`)

#### `coredll` runtime and ARM entry (large; lift-only baseline)

- Missing: The readers handle CE PE32 ARM, MIPS and SH files, CAB/MSZIP installers and supported setup/resource records. ARM and Thumb images already relocate, discover and emit C, but import traps have no `coredll` runtime and there is no runnable guest stage. MIPS and SH reader support is not a lift path.
- Why: The emitted program cannot start with the correct CE ABI or make its first system call.
- Where: `guests/wince/formats/`, `guests/wince/guest/`, `cpus/arm32/`, `docs/coverage/wince/machines.tsv`.
- Read first: `guests/wince/STATE.md` for CPU profiles, relocation seeds and coprocessor call boundaries.
- Verify: Stage a small authored ARM or Thumb PE, check relocation at two bases, and verify one `coredll` call and exit with a named refusal for unsupported imports or machine types.

### WonderSwan (`ws`)

#### Banked V30MZ execution and devices (large; synthetic only)

- Present: `make -C runtime test-ws` checks the bank bus, timers and interrupt controller and runs lifted Color code through RAM and three VBlank handlers over six timing frames, not rendered frames.
- Missing: same-PC execution across bank switches and monochrome execution have no end-to-end proof. Only statically discovered RAM forms with matching instruction bytes run; unknown RAM, SRAM and boot ROM code stop by name.
- Missing: boot ROM execution and hardware timing validation. Reset uses ares power-on values, not verified post-boot state. The instruction census does not measure hardware accuracy.
- Unverified on hardware: a disabled timer at counter 1 still requests an enabled interrupt on each corresponding blank. This follows ares and [WSdev Timers](https://ws.nesdev.org/w/index.php?title=Timers&oldid=117), not a device measurement.
- Missing: display output, sound and keypad input. Bind them to the shared host window, audio and input paths.
- Missing: DMA, serial, low-battery NMI, EEPROM commands and RTC. SRAM bank changes are in memory only; small mirrors do not track direct writes. Use shared saves for persistence.
- Missing: CLI integration, external conformance suites and real cartridge runs.
- Why: Synthetic code checks dispatch and line timing without proving the remaining devices.
- Where: `guests/ws/`, `runtime/cpus/v30mz/`, `runtime/guests/ws/`.
- Read first: `docs/coverage/ws/notes.tsv` and `guests/ws/STATE.md`.
- Verify: Execute two banks at the same offset, compare the answers and reload a saved value on mono and Color. Compare timing with authorized hardware data.

### Sharp X68000 (`x68k`)

#### Human68k program and machine bring-up (large; no runnable baseline)

- Missing: Floppy and hard disk readers inspect Human68k files and HU executables, but there is no CPU wiring, runtime or guest stage.
- Why: Extracting an HU executable does not apply a running machine's memory map, DOS and IOCS services or display and sound behavior.
- Where: `guests/x68k/formats/`, `guests/x68k/tools/`, `cpus/m68k/`, `docs/coverage/x68k/areas.tsv`.
- Read first: `guests/x68k/README.md`.
- Verify: Load an authored HU from a synthetic image, check entry and memory layout, and run one documented DOS or IOCS call with a known result and exit.

### Xbox (`xbox`)

#### Interrupt delivery and kernel/device expansion (large; synthetic baseline)

- Missing: The guest reads XBE and XDVDFS, resolves imports by ordinal and lifts 32-bit x86. A synthetic XBE runs through the CLI with a subset of memory and thread services. Interrupt objects are partly modeled, but interrupts are not delivered; graphics, audio and controllers are absent.
- Why: A thread can start without proving that device events wake it or that a program can present frames, play sound or read a pad.
- Where: `guests/xbox/stage/`, `runtime/guests/xbox/interrupt.c`, `runtime/guests/xbox/hal.c`, `docs/coverage/xbox/devices.tsv`.
- Read first: `docs/coverage/xbox/notes.tsv` and `runtime/guests/xbox/README.md`.
- Verify: Extend `relift/tests/e2e_xbox.rs` with one authored device interrupt and check registration, delivery, acknowledgment and waiter order before adding display and input fixtures.

### Xbox 360 (`xbox360`)

#### CLI and kernel beyond `DbgPrint` (large; synthetic execution and QEMU CPU baseline)

- Missing: Clear XEX with no or basic compression loads and lifts on the Xenon profile. A synthetic test runs through the crate/runtime with `DbgPrint` only, but there is no relift CLI stage, broader kernel/XAM HLE, GPU, audio or input.
- Why: Matching QEMU output for a CPU test does not prove console kernel, device or application startup behavior.
- Where: `guests/xbox360/formats/`, `guests/xbox360/guest/`, `runtime/guests/xbox360/`, `gpus/xenos/`.
- Read first: `guests/xbox360/STATE.md`, `docs/coverage/xbox360/kernel.tsv` and `docs/coverage/xbox360/xam.tsv`.
- Verify: Expose the authored XEX through import/build/run, keep its known stdout check, then add one measured memory or thread import at a time with ordinal resolution and explicit unknown-import stops.

### Xbox One (`xboxone`)

#### Planned format and ABI baseline (large; no hardware or runnable baseline documented)

- Missing: Planned only. The coverage inventory has CPU and GPU ISA tables, not an Xbox One loader, runtime or CLI stage. The README lists no public OS or graphics spec for the guest.
- Why: An ISA inventory does not define what executable inputs, kernel calls or graphics packets the guest can use.
- Where: `docs/coverage/xboxone/areas.tsv`, `docs/coverage/xboxone/isa.tsv`, `README.md`.
- Verify: First identify publicly documented input and ABI surfaces and write synthetic format fixtures. Require an authored executable with a measurable exit before describing a runnable guest; treat GPU support as a separate milestone.

### ZX Spectrum and Amstrad CPC (`zx`)

#### Spectrum snapshot execution and tape flow (large; reader-only baseline)

- Missing: TAP, TZX/CDT, `.z80`, Spectrum/CPC `.sna` and DSK/EDSK inspection is present. The Spectrum still has no CPU-to-machine wiring or runnable guest. Several TZX control-flow blocks are framed without executing jumps, calls, returns or selections.
- Why: A snapshot's stored registers and banks and a tape's block listing do not reconstruct a running ULA, keyboard or tape input.
- Where: `guests/zx/formats/`, `guests/zx/tools/`, `cpus/z80/`.
- Read first: `guests/zx/README.md` and `docs/coverage/zx/notes.tsv`. Treat a standalone CPC machine as a separate stage from shared media parsing.
- Verify: Restore an authored Spectrum snapshot, lift the entry and drive a known screen and keyboard result. Add a separate tape case with bounded call/return and pulse assertions.

## 2. CPU and GPU translators

- PS5 level-zero pixel snapshots accept 2D `IMAGE_SAMPLE_LZ` with `S_LOAD_DWORDX16` image tables, no WQM and a proven four-word inline constant sampler per sample. `S_MOV_B64` literals with bit 31 set are refused. Exact pixels on AMD hardware remain unproven.

- Ordered pixel snapshots can fetch one masked red channel from a single-level 64×64×32 R16_UNORM array before sampling a 2D image. For linked center XY with FP16 color, a samplerless first array slot remains reserved for that bounded path. The catalog does not distinguish its unchecked fetch from a guarded material fetch; do not substitute a smaller RGBA8 view or assume out-of-view R16 slices read zero. Stride-16 sampler reads use the unscaled byte limit, as in the indexed sampler: RDNA 2 Tables 33 and 37 disagree on the units of `NUM_RECORDS`. Probe the ambiguous range and check the array fetch and packed result against hardware.

- PS5 draw device procedures are cached only on the device built with the draw hook. The same device reuses physical limits and plain RGBA8 UNORM and sRGB format features. Copies and interposed resolvers keep live queries. Other formats, extended and usage-specific queries and compute grid dispatch remain uncached. Device loss still stops the session; a new table is not recovery of lost resources.

### PS5 conditional PIX1 fragment compilation

- Long PIX1 read runs share a fault exit per straight block. This does not bound driver control depth across many distinct branches or loop exits. Check the target driver before admitting those shapes; a clear fault word alone is not evidence of coverage.

- PIX1 can save entry coverage and remove a proved predicate in one wave-width `S_ANDN2` before restoring exact EXEC. [Tests](gpus/amdgpu/tests/pixreduce.rs) cover SGPR and VCC destinations. Unknown mask writes, aliasing the live save, unproved SCC exits, memory issue between retirement and exact restore, and loops after such an exit remain refused.

- PIX1 allows normalized waits between exports and plain V_MOV_B32 after EXPCNT zero since the latest export. No interior branch entries, new reads, post-DONE work or live NULL-only exits. Other interleaved arithmetic and partial export waits before a move need a source lifetime proof.

- PIX1 raw MUBUF byte and short loads require one immutable grant and descriptor extent for the entire containing word. Guest OOB returns zero; an in-bounds odd short or partial backing word faults. D16 merges, stores, atomics and unproved format conversions remain unsupported. This is compiler support, not host admission or a console result.

- PIX1 accepts an uncompressed disabled MRTZ VM DONE only on a proved quiet exit through a full-width EXEC clear. Like disabled MRT0 it contributes no attachment or value. This is the ordinary pixel retirement model, not a PS5 hardware claim: RDNA 2 Table 106 reserves zero EN for NULL. A disabled export following DONE on the same path and programs with no enabled output remain unsupported.
- PIX1 projected arithmetic at FLOAT_MODE 0xc0, IEEE off, reuses the graphics ALU. LOG/EXP/RSQ/SIN/COS require the immutable ABI 3 bank at set 1 binding 2, even for prefix-only reads. SQRT and RCP use private data. gfx1036 evidence is not a PS5 measurement. No guessed unary scaling, byte-selected floats, temporary-mask definitions, DPP peers or unchecked half siblings. The host must match `PixelAot.math_bank` exactly and supply the bank before admission.
- PIX1 launch: match ENA and ADDR exactly, including reserved-but-unused slots. Only one perspective center pair is tracked. Sample and centroid, linear or additional pairs need independent I/J lifetimes. Raw position W, front face and ancillary stay unproved; only single-sample ID and fine-rate extracts with intact provenance can be projected. Require standard single-sample positions, full sample masks and fine shading for coverage.
- PIX1 linkage: compare NUM_INTERP, producer channels, P0 flat mask and packed halves before selection. Require first provoking vertex for flat P0 and dense triangle order for packed P1LL/P2 through PARAM15, with two linkage bits per location. Flat-only, deltas, P1LV, packed PARAM16 and above, or remapped and default attributes require a separate proof. Packed rounding evidence is from gfx1036, not PS5.

- PIX1 still caps the complete projected graph at 4096 reachable instructions. Skipping loop discovery for strictly forward edges does not bound memory expansion, loop work per invocation or driver compilation time.
- Detached `pixel_hints::analyze` describes conditional scalar reads through user pairs or one prior read only. It proves neither issue nor authority. Unresolved origins, indexed or variable-size reads and deeper chains need separate proofs. A coherent private owner and typed catalog linkage are required before live use.
- PIX1 validates the split MIMG opcode for a conditional first 2D FP32 gradient sample. Opcode 160 follows the measured gfx1036 forms only, not a PS5 measurement. This does not enable implicit sampling in the ordinary table; require proved helper coordinates and sampling policy before use. Bias, packed coordinates and arrays need separate gradient proofs.
- PIX1 typed slots require a DIM-aware packer, per-binding inert views and an authorized owner for each explicit operation, including 1D where the ordinary descriptor plan admits only implicit samples. Reject unknown classes, class exhaustion, incomplete cube groups, other layouts and unproved filtering before submission. Verify mixed-class pins and full backing spans before enabling draws.
- `lower_pixel_aot` is opt-in compiler output, not draw admission. Require exact center linkage, current resource authority, validated ranges and typed views, private attachments and successful fence, fault and publication checks before enabling any host route. No retry or fallback after an issued draw.
- PIX1 requires one final export sequence with up to eight dense color targets (32_R, packed FP16 RG/RGBA or 32_ABGR) and optional bounded 32_R depth. Sparse slots, repeated or alternate exports, other formats, stencil and sample masks need separate proofs. Require the exact shader mask and both SPI formats, late tests and compatible private attachments before admission.
- Only proved local P behavior is in scope. Missing helper or wave proofs, implicit derivatives, unsupported memory forms, effects after export, uncertain wait completion, and unsupported control remain stops. Loop fuel exhaustion and missing grants or descriptor pairs invalidate the whole private result, not only the reporting pixel.
- The separate PIX1 center-UV experiment is not draw admission. It captures only a straight, whole-quad, linked FP32 P1/P2 slice before helper exit for a first plain 2D sample. Require the full raster, finite helper, resource and issue proofs. Generic Vulkan Grad does not establish PS5 mip selection. Later implicit samples, prior vector reads, changed I/J, bias and clamp remain stops.
- [Direct PIX1 packing](runtime/guests/orbis/pix_typed.c) checks 1–128 typed slots against one prepared pin per original use, including aliases. It does not authorize sources, create objects, prove implicit derivatives or enable game draws. Explicit 1D still lacks an owner; dynamic lookup stays capped at 16.
- PIX1 2D comparison uses a separately typed single-level D32 view and exact comparison sampler. Unsupported hosts must reject before packing. Only level-zero gathers, identity RGBA8 size queries and fetches with checked integer zero mip are proved here; array comparison, automatic LOD queries, offsets and nonzero integer levels require separate proofs.
- `PixelLimits::lower_exact` assigns up to 128 first-use slots; each use must have a single independently authorized pair across the whole draw. A changing loop source, alternative pair or unproved alias is not a host grant. The dynamic switch remains limited to 16.

### PS5 structured pixel sample inputs

- PIX1 packing is detached: one distinct image/sampler pair per use. No source authorization, generation pinning, submission or publication. Alternative pairs for one use still require an explicit host policy.
- PIX1 typed recipes require immutable ordinary MIMG pins. No active explicit 1D owner, partial cube, multi-level, compression, metadata, border sampling or live Vulkan resource ownership. Only the private single-level RGBA8 and D32 profiles have typed placement.

- PIX1 matches only sealed in-memory compiler rows and authored direct AUTO draws with an ordinary side-effect-free VS, identity center parameters, no math bank, and one private linear RGBA8 or RGBA16F target with optional isolated D32. No live source for the pin, exact code extent, physical span identities, capabilities or isolation proofs; no serialized catalog, dispatch or publication.

- PS5 checked scalar CB0 profiles are planning-only. No real eligible draw has been demonstrated. Before execution prove live queue ownership, immutable inputs, attachment isolation, reached demand and final-only publication; NGG and non-scalar profiles remain outside this planner.

- Dense Wave64 center interpolation and mixed P0 need the same slot numbers and exported components in both stages. Sparse, defaulted or remapped inputs and entirely flat launches need distinct link proofs. The catalog encodes 1–31 parameters; device varying limits still apply.
- Raw position W: compare guest and host bit patterns across nonuniform clip W, clipping, viewport edges and helper invocations. A numeric tolerance on one reciprocal fixture does not establish bit equality or a rounding rule.
- Front face: require documentation of `FRONT_FACE_ALL_BITS` and its reset value, or raw front/back VGPR captures with reset, clear and set controls and both winding conventions. A Boolean SPIR-V value alone does not establish the guest encoding.
- Ancillary: only proved SampleID and fine-rate extracts are projected. Other fields need a documented bit layout, matching pipeline state and a raw-register oracle.
- Interpolation and coverage: require matching ENA/ADDR, standard single-sample positions, fine rasterization and full sample masks. Paired center and centroid require BC_OPTIMIZE_DISABLE. Other modes need per-sample and helper coverage oracles, including when centroid data can be absent.
- Wave32 uses single-word masks, not Wave64 mask pairs. Acyclic sampled programs may use explicit level, explicit gradients, loads or queries of image extent without WQM. Implicit sampling, LOD queries and gathers require whole-quad coordinates on every path except for 2D `IMAGE_GATHER4_LZ`, `_C_LZ` and their offset forms (RDNA 2 §12.16, opcodes 71/79/87/95). These gather from the base level without derivatives; the snapshot still requires one view level and equal min/mag filters. Exact-only results cannot supply a later cross-lane read. Array gathers and loop retirement retain the old guard; undefined helpers are not synthesized.
- A level-zero gather does not prove a later depth export falls in [0, 1]. Two such pixel shaders still stop at `unbounded MRTZ depth`; they need a separate range proof for the exported value. Changing cohorts inside loops or temporary masks need a separate fixed-point proof of every helper write and restore.
- Packed interpolation uses two control bits per parameter in a 32-bit catalog field. PARAM16 and above stop at `packed parameter outside linkage`. Extending this needs matching compiler and draw records. Modified interpolation operands, partially defined packed reads and a changed or unknown primitive mask in M0 require independent proofs; the supported FP16 path uses mode 0xc0, non-IEEE and DX10 clamp.

### PS5 structured pixel samples and arithmetic

- Sampled center color output accepts one export per dense target in any order (up to eight), VM first and DONE last, with unchanged EXEC. 32_R, 32_ABGR and FP16 RG or RGBA may mix. Sparse targets, repeated writes and other masks still need a final-value proof. The device must support the attachment count and independent blending.
- PS5 sampled MRTZ: require one uncompressed 32_R with a defined +0 or normal unit literal, incoming window Z, eligible sampled texel or a move, plain select or plain min/max of such values on every path. When Z depends on a texel, all resolved snapshot views must be uncompressed R8, R16, RG8 or RGBA8 UNORM with nearest or linear filtering. These filters combine only unit-range texels, zero/one selectors and black/white borders. Float, signed, sRGB, block, PCF and anisotropic views need another proof. No assumption about console clamping of NaNs or values outside [0,1].
- PS5 sampled depth and color share a contiguous exact-EXEC tail, VM on the first color (or lone Z), DONE last. Order-dependent and repeated exports, stencil reference, sample mask, multisampling, early Z, conservative depth, bias, clamp, non-unit viewport, non-writable or non-D32 targets are not covered. Sampled discard requires a proved survivor mask and late Z. Verify the guest VM order and range rules on hardware before extending them.

- Structured snapshots freeze up to 1,536 scalar words, including descriptor spans. More than four image bindings or 128 words require a version 8 record with the exact load extent. Devices with smaller per-stage, descriptor-set or storage limits refuse the draw. Constant indices into a descriptor array would still count every element against the ordinary limits.
- Structured pixel materials accept at most 256 unconditional image sites and 128 combined bindings. Above the legacy 32-site or 1,024-word envelope, identical frozen image and sampler definitions share a slot only for matching view, depth, query, access and clamp requirements. A register reload is a new definition. No indirect descriptor selection or unproved conditional reads.
- The Orbis draw spare retains at most 128 texture allocations totaling 64 MiB. It does not cache their contents. A multi-image draw still reads and uploads the texture data again.
- The buffered and discard pixel paths and structured sampling share `Tx::fma` (GLSL.std.450 Fma) for fused forms. The interpreter fuses; the Vulkan path has no additional per-driver proof of single rounding. Test cancellation residuals on each target before claiming exact fused results. MAC/MAD without F use separate noncontracted multiply and add. Table-backed elementary operations reproduce the existing measured AMD references, not console measurements.

### PS5 discard snapshots: saved coverage exits

- After an in-place saved-mask reduction and an SCC0 null exit, Relift can stop a draw on a scalar read that every wave would skip. Even a successful read can call a memory provider, record a shadow access or install a memory mapping. Packet order and bounds checks do not guarantee a stable mapping or a side-effect-free read. Relift cannot defer a failed read until a pixel actually executes the load. [RDNA 2 §3.3](https://gpuopen.com/download/rdna2-shader-instruction-set-architecture.pdf) distinguishes scalar execution from the vector execution mask.

### PS5 discard snapshots: temporary EXEC masks

- Wave64 `S_CBRANCH_EXECZ` can skip lane-local work after `V_CMPX` when every nested exit reaches the same `S_MOV_B64` restore of the original EXEC. The body may fetch an image or sample with explicit gradients or level, but it cannot copy scalar registers, read scalar memory, change saved masks, use implicit derivatives or define a previously missing value for restored lanes. Other saves, crossing regions and branches that re-enable lanes still need separate proofs. A register copy that is dead at the join does not make a scalar load safe to move. An overlapping read on another path is not enough if its address can change or the branch can skip it. Whole-quad helpers alone do not prove that a live pixel took the branch.


### PS5 discard snapshots: scheduled implicit samples
- Require `vmcnt(0)` before any read or overwrite of any returned component. Only independent lane-local vector operations, scalar buffer words, NOPs and waits may intervene. Branches, additional image traffic, cross-lane or relative operations, swaps, CMPX and partial waits alone still stop. The dead P1 exception does not permit overwriting a pending sample result.
- Wave64 whole-quad mode may narrow the live saved user pair in place with `S_ANDN2_B64` against VCC only before `S_CBRANCH_SCC0` to the null tail. A different destination, a stale saved pair, a different mask or a split exit cannot use this exception.
### PS5 discard snapshots: indexed loop reads

- Wave64 position XY snapshots with multiple render targets accept one `S_ANDN2_B64` reduction of EXEC into VCC, an SCC0 null exit and a restore of EXEC from VCC. Only `DB_SHADER_CONTROL` 0x40 or 0x1050 is accepted, with depth, stencil and bounds off. Require a keyed DX10 clamp mode and waited prefix loads. Wave32, extra mask writers, branch-dependent memory, live I/J or Z/W, texture reads and unproved MRT masks still stop.

- The pixel retirement loop accepts one unconditional `S_BUFFER_LOAD_DWORD` with an invariant descriptor, a zero-based byte counter and a four-byte increment. The 128-word snapshot includes the terminating header visit. Other steps, multiple indexed reads, conditional reads and unproved bounds still stop. Prove their addresses and read guards before widening the snapshot.

### PS5 structured pixel snapshot expressions

- Private checked draws can freeze 512 scalar address expressions of depth 32, including unsigned carry chains. The host rebuilds pointers and offsets from launch words and validated earlier answers. Wave-dependent inputs, selects, recurrences and unequal joins stop. This does not publish draws or resolve image descriptors.

- Sampled cube-coordinate ALU follows RDNA §12.12 with ordered Z, Y, X priority. Cube OP_SEL, CLAMP and OMOD remain refused; no console result for NaN payloads is claimed.
- RDNA 2 §§8.2.1, 8.2.4–7: FP32 `IMAGE_SAMPLE_L` and `IMAGE_SAMPLE_LZ` DIM=3 use projected S,T and `8*slice + face` (+X, -X, +Y, -Y, +Z, -Z). Only normalized nonseamless point/clamp sampling and valid face IDs are covered. Implicit derivatives across faces, explicit gradients, packed addresses, offsets, depth, anisotropy, seamless filtering and cube fetch stay out.
- Cube T# TYPE=11 uses square power-of-two RGBA8 `4KB_S`, whole six-face groups and a view from level zero through MAX_MIP. Linear, R_X, BC, metadata, partial mip views and incomplete face groups stop. The 2D-array upload is bounded by `maxImageArrayLayers`; the hardware equivalent is unverified. 1D array and multisampled views are not enabled here.
- DIM=0 `IMAGE_SAMPLE` uses one normalized FP32 coordinate, implicit derivatives and a native 1D view. T# TYPE=8 requires linear single-level identity RGBA8, height one, default pitch and point/clamp sampler. Packed coordinates, other levels, filters and offsets stop.

- Sampled VOP3 FP32 MAD, FMA and three-input extrema use each source's ABS then NEG before the keyed output clamp. Output scaling precedes clamping. OP_SEL and missing helper inputs remain stops. P1 may consume and replace I; reading I again, replacing J early or using a mismatched P2 is not proved.
- SDWA F16 compare inline floats use binary16 in the low word (PC gfx1036 unaliased NEQ measurements, not PS5). Selecting the upper word of an inline float remains unverified and stops; this supplies no overlap permission.


- Sampled pixels may reuse the launch primitive SGPR for a frozen load, uniform scalar result or compare mask. A predicate kills the launch word but not an earlier M0 copy; both destination words in Wave64 must be ready. RDNA 2 §6.2.4 forbids Wave64 overlap of a scalar input and mask output. For sampled pixels in MODE c0 with IEEE off, the original scalar word in both passes is an inference from gfx1036, not a PS5 measurement (c34f5a55ae). For a VGPR right operand, only full, unmodified SRC0 from either destination word qualifies: compact VOPC to VCC, or VOP3 or explicit SDWA to an aligned ordinary pair, for U32 LT/EQ/LE/GT/NE/GE, I32 LE and F32 LE/NEQ. Separately, gfx1036 capture ae4eaca4b6f5d7a5 supports Wave64 SDWA F32 NEQ with inline SRC0 and VCC_LO SRC1, both unmodified DWORD, to implicit VCC (SDST bits zero) or explicit VCC. This does not cover VCC_HI as SRC1, other pairs, other opcodes or modes. Other aliases, use of either old word as scalar data after the write, and selects without a complete reaching predicate remain refused. Every path to a copy into M0 must still carry the original launch word, including paths through loop latches. Reconstructing the word, changing a frozen binding, reading a pending result or observing scalar work after lane retirement remains unsupported.
- Opt-in PS5 compute Wave64 c0 IEEE off DX10 on reuses that measured inline NEQ overlap only. New extrema clamps require unmodified SDWA DWORD inputs and destination. MAD accepts literal clamp, VOP3 clamp with NEG 0/1/4 or plain half scale. Bare WaveForms still refuses modified MUL; only the measured WaveMath and FAST paths supply its rounding proof. No geometry launch or operand proof.
- FAST Wave64 compare aliases are inferred from PC gfx1036 full and split EXEC measurements (6e2d6185133065f4), not a PS5 measurement. AMD RDNA 2 §6.2.4 gives no guarantee of the original scalar value in the second pass. Only the measured combinations in `valu/compare_alias.rs` extend the existing exceptions; no inline F16 alias, special pair, new carry or CMPX permission. Require a separate measurement and launch, readiness and retirement proofs before widening.
- Additional FAST Wave64 SDWA overlaps use capture 81d014383b6fd315 on PC gfx1036, not a PS5. Only low-word roles with a distinguishing reread case extend the table. High-word trials and low NLE/NEQ against zero or NGE with zero on the left gave no such evidence. No new explicit VCC, sign-extension, modified operand or CMPX cases.
- The detached FAST point snapshot accepts authored compact POS0 starts and one authorized window only. It cannot detect a torn native write, prove a common capture instant, infer PS5 worker grouping or start values, bind live shaders or authorize a guest store.
- Opt-in Wave64 RESINFO is descriptor-only (RDNA 2 §§8.2, 12.16). Require ready checked T# words; only A32 1D X/W, 2D XY/W and 2D-array XYZW masks. Unsupported controls, other dimensions, invalid views and out-of-view mips stop. No memory permission, wait proof, texture binding or geometry dispatch is supplied.

- Uniform scalar guards and byte indices may depend on written user words and waited earlier loads. Lane comparisons, entry coverage, SAVEEXEC and unresolved EXEC/VCC masks cannot authorize a draw-time read. Path joins that disagree still lose the affected source.
- An expression is not an image, sampler, pointer or buffer descriptor span. Constructed and split descriptors still require a separate binding proof. Shader coverage and forward-branch checks apply independently of the snapshot.
- The ALU wraps at the instruction width. The final index plus byte immediate must be aligned and below 1 MiB without wrapping. The complete read must fit the descriptor range and pass the ordinary memory and attachment checks.

### PS5 guarded quad parameters and scalar loads

- Before WQM, `S_AND_B32` in a frozen prefix takes a user or waited word and an inline integer or literal mask. Its result can feed byte conversion and post-join extraction, not a guard, address or descriptor. Preserve pending words, saved EXEC and the incoming primitive mask. Vector writes here still lack helper-lane values; prove their uses or overwrites before admitting them.

- Between the primitive mask move and WQM, `S_MOV_B32` can write an inline or literal constant to an ordinary SGPR or VCC half. It cannot overwrite the primitive input, M0, saved EXEC or a pending result. An unrelated move does not retire loads. The constant is not a user word, descriptor root, snapshot index or frozen guard operand.

- A prefix with `S_LOAD_DWORD` or `S_BUFFER_LOAD_DWORD` freezes the proven direct and buffer loads before the first SCC branch in issue order. Record version 9 compares two frozen or user values with `S_CMP_EQ_U32` (at least one frozen). Pending values and new snapshot loads inside the branch stop; the image and sampler descriptor loads retain their separate proof.
- Version 10 compares a waited snapshot word with inline bits (integer or raw 32-bit float encoding), in either order, using the SCC branch polarity. A following `S_CSELECT_B64` can select whole-quad EXEC or zero, not a new guard source. Pending loads, saved EXEC overwrites and other mask inputs stop.
- A VOP2 `V_MUL_F32` can read a waited frozen word with a whole-quad vector. Unwritten, unretired and path-only values still stop.
- Version 11 tests one bit of a waited word or compares its masked value with a constant (`S_AND_B32` then `S_CMP_LG_U32`). Register masks and pending words stop. Discard `S_CSELECT_B64` preserves a descriptor source only when both pairs have the same provenance; different selected addresses need a draw-time choice before any read. Buffered `S_ADD_I32` does not prove a new memory address.
- Before the guard, matched `V_INTERP_P1_F32` / `V_INTERP_P2_F32` pairs use perspective center. Beyond `ATTR0.xy`, only dense NGG parameters with identity routing and all read components exported link. The sample takes an XY or ZW pair. `V_INTERP_MOV_F32` reads P0 from the same linked parameters, not from a flat input. P10 and P20, sparse inputs, flat or default routing and wider rectangles still stop.

- Guarded quads still require the entry primitive mask and packed half exports. The discard route checks a separate instruction schedule. SDWA `V_ADD_NC_U32` and `V_INTERP_P1LL_F16` still stop in guarded arithmetic.

- A scalar shift does not prove that a branch is uniform. Guarded quads refuse pending scalar loads at the branch and overwrites of a live descriptor table. A wait inside one arm cannot retire a load on the other. Sampling in both arms needs a common join, waited image and sampler bindings for each use, and coordinates defined for every helper lane. Relift does not support arbitrary branches with samples in both arms, even in a bounded loop.

### PS5 discard snapshots: nonzero quad sampler masks

- A sampler word-three OR with a proved zero quad shift may use a temporary `S_MOV_B32`. A moved integer or literal must leave bits 12–29 clear. A moved load must be waited and form one contiguous four-word sampler with its prefix. Split sources, unknown joins, and ORs with arbitrary loaded data or saved execution masks remain unproved.
- A proved zero quad mask shifted directly into sampler word three uses the frozen three-word prefix and an explicit zero, not the old fourth word. A different shift, a missing or overwritten source, or a nonzero mask still stops. This does not prove that arbitrary sampler AND/OR operations preserve the descriptor.
- `guests/orbis/stage/src/shaders/graphics/quad_sampler.rs` only folds a word-three OR when the comparison against one uses the single-sample ANCILLARY bit 8. The original descriptor then stays intact. RDNA 2 §8.2 lists border fields at 107:96 and 127:126 but does not define 123:108. Do not treat other masks as inert. Measure their effect with a changed-LOD control and partial quads before extending the translation.

### PS5 discard snapshots: remaining launch inputs

- `gpus/amdgpu/src/lower/tx/discard.rs` reserves Z, W and front-face slots but refuses live reads. Only the single-sample ANCILLARY bit-8 unsigned extract is proven; do not assume zero for other bits. Check layer, viewport and multisample routing against hardware before widening this proof.
- Pair P1/P2 under the same execution mask before permitting interpolation across guards or after coverage changes. Verify channel linkage, changed input masks and exact survivor and discard pixels on a barycentric-capable Vulkan device.

### x86 and x86-64: encodings without a template (medium per family)

- Missing: both template tables still lack AES rounds and key assist, carry-less multiply, GFNI, AVX2 gathers, SSE4.2 string compares, reciprocal estimates and some FMA encodings (other FMA encodings have templates). The lifter handles ordinary string operations and some system forms separately. The generator's `cpus/x86/gen/missing*.txt` lists are not a list of everything that stops at run time.
- Why: binaries built for a newer CPU can hit `NoTemplate` even with no run-time feature selection. The shipped CPUID mask does not advertise AES-NI, PCLMULQDQ, GFNI or FMA; the Sail feature flags are not the advertised mask.
- Where: `cpus/x86/src/lift/{mod.rs,hand.rs,generated,generated64}`, `cpus/x86/src/{features,profile}.rs`, `runtime/cpus/{x86,x64}/cpuid.c`, `cpus/x86/gen`.
- Read first: The missing lists in `cpus/x86/gen/missing.txt` and `cpus/x86/gen/missing64.txt`, and the generator notes in `cpus/x86/README.md`. Check the form and its exception behavior against the architecture manual before adding semantics.
- Verify: compare the new forms in both modes against native known answers and run `scripts/ci/tests-x86.sh`. If adding a CPUID bit, first check that the whole advertised family lifts and add a fixture that selects it.

### PowerPC 750: the data cache is not modeled (medium)

- Missing: on Gekko and Broadway, `dcbi` checks privilege but does not discard a dirty cache line; `dcbf` and `dcbst` do nothing. The locked cache and instruction-cache invalidation are separate and already have paths.
- Why: an invalidate after a store should recover old memory, and DMA can read stale bytes until software flushes a line. With no data cache, both see the new bytes.
- Where: `cpus/ppc/sail/{system,power}.sail`, `runtime/guests/gc` and its DMA paths.
- Read first: the IBM PowerPC 750CL User's Manual, chapter 3 and the `dcbi` description.
- Verify: a synthetic DOL tests store/invalidate, store/flush and DMA visibility against a GameCube or Wii recording.

### PowerPC Xenon: floating-point cases without console answers (medium, needs a capture)

- Missing: scalar arithmetic in non-IEEE mode and some reciprocal-estimate inputs stop through `FpUnknown`. VMX floating-point multiply-add rounding and VMX128 dot-product order follow reference results, not a Xenon capture.
- Why: a stopped instruction cannot run the program, and a different rounding step changes the result even when the instruction runs.
- Where: `cpus/ppc/sail/{fp,vmxfp,vmx128}.sail`, `cpus/ppc/tests`.
- Read first: `cpus/ppc/README.md` on Xenon differences and the operand handling in `FpXenonNi`, `fres` and `frsqrte`.
- Verify: capture operand and result bits and status flags on hardware, including subnormal inputs and vectors that distinguish fused from rounded multiply-add, then use the captures in known-answer tests. Label unmeasured cases.

### GameCube: code written at run time beyond the boot trace (medium)

- Missing: the build-time trace watches exception vectors with neutral answers for most devices. It stops at the first interrupt enable, a return from the installed system-call vector with both IRQ entries in place, or a disabled-interrupt self-loop. It does not discover a routine written later or reached only through a device response it cannot supply.
- Why: the program can stop at missed code and need a dev capture and a rebuild; a release build must not interpret it.
- Where: `guests/gc/guest/src/trace.rs` (`trace`), `core/analyze/src/trace.rs`, `runtime/guests/gc/run/run.c` (`rl_gc_code_init`).
- Read first: the trace's watched ranges and `Bus::neutral`, then the dev-capture path in `docs/abi.md`.
- Verify: `cargo test -p relift-gc --test trace`; use synthetic DOLs that poll a device before installing vectors and install a routine after the existing stop. Check no missed dispatch and no interpreted guest instructions in the built output.

### GameCube: arbitrary DSP programs (large)

- Missing: DSP boot mail, uploads, audio DMA and several high-level tasks already have handlers. The runtime dispatches mail to those handlers; it does not translate and run a newly uploaded DSP program.
- Why: an upload with a different mail or mixing protocol can hang or produce the wrong audio. A high-level shortcut is not a replacement for the DSP path.
- Where: `runtime/guests/gc/{dsp,audio}.c` (`rl_gc_dsp_mail`, `rl_gc_dsp_write`) and a DSP lifter.
- Read first: the DSP upload/mail protocol in `runtime/guests/gc/dsp.c` and hardware documentation on DSP memory and DMA.
- Verify: upload a synthetic program not handled by the high-level tasks. Compare its mail, DMA completion and samples with a console record and confirm the DSP code was lifted ahead of execution.

### MIPS R3000A: hardware checks for load delay and instruction fetch timing (medium)

- Missing: Hardware comparisons for load delays across blocks and exceptions, and for the instruction cache and fetch costs already modeled by the PlayStation runtime.
- Why: the old or new register value can select a different branch, and fetch time changes when devices and interrupts are seen.
- Where: `cpus/mips/src/r3000a/lift/{mod,rt}.rs`, `cpus/mips/tests/r3000a_delay.rs`, `runtime/guests/ps1/{mem.c,run/run.c}`.
- Read first: the PSX hardware notes on load delay and the instruction cache; `rl_ps1_access_cycles` is for data accesses, not a fetch model.
- Verify: Run public or synthetic fixtures on a console and in relift. Compare register values across block and exception boundaries, and the timing of cached and uncached instruction fetches.

### MIPS R5900: real COP0, TLB and cache effects (large, coordinate)

- Missing: integer loads, stores and delayed branches have templates, as do integer, MMI, FPU and VU0 macro operations. The PS2 runner handles memory and exceptions in part, but `rl_ee_tlb`, `rl_ee_cache` and `rl_ee_cp0_sync` do nothing, COP0 Count advances by a fixed step per read and the coprocessor condition is constant.
- Why: a program that uses mapped addresses, waits for timer interrupts or relies on cache operations can see the wrong memory or timing.
- Where: `cpus/mips/src/r5900`, `guests/ps2/guest/src/frontend.rs`, `runtime/guests/ps2/{ps2,kernel}.c`.
- Read first: R5900 system-coprocessor and exception rules; the frontend's split between memory accesses and runtime intrinsics.
- Verify: synthetic EE programs for address translation, TLB faults and timer interrupts, with register and cycle results from hardware. Keep ordinary ELF fixtures passing.

### PlayStation 2 VU0 and VU1: micro mode (large)

- Missing: VU0 macro instructions lift and the runtime stores both units' memory. `rl_ee_vu_callms` stops on a micro-mode start, and VPU-STAT reports both units idle. Code uploaded for either unit is not scheduled and run as lifted microcode.
- Why: programs that send work to the vector units stop, or never see the results or busy state they expect.
- Where: `cpus/mips/gen/vu.sail`, `guests/ps2/guest/src/frontend.rs`, `runtime/guests/ps2/ps2.c` (`rl_ee_vu_ctrl`, `rl_ee_vu_callms`) and a micro-mode frontend.
- Read first: the VU instruction and pipeline documentation; `cpus/mips/tests/r5900_vu0.rs` covers macro mode, not micro mode.
- Verify: use synthetic uploads for VU0 and VU1, including a paired upper/lower instruction, branch delay and busy-to-idle transition; compare registers and memory on hardware and check that the uploaded code runs as lifted code.

### SM53: Maxwell cases inside decoded forms (large; coordinate)

All 293 decoded forms have lowering entries: 185 exact, 26 exact and pseudo, 82 pseudo, and **zero whole-form stops**. That count is not a claim that every operand combination works. [LOWERING.md](gpus/sm53/LOWERING.md) records the cases by form; the remaining stops include:

- **Control and synchronization:** clip-state tests other than the lowered `EXIT.FCSM_TR` case, unsupported combined tests and guards, `.CA`/`.LMT`/`.U` branch modes where listed, bank targets, missing base for absolute jumps, invalid indirect destinations, `.NOINC` on call/return forms, `.KEEPREFCOUNT`, unresolved or ambiguous stack pops and pushes at multiple depths, and partial barriers, `ARV`, `SCAN`, `SYNCALL` or non-`PT` `SYNC` on `BAR`.
- **Flags and integer arithmetic:** affected `.CC`, `.X` and predicate operands; reading or writing the condition code with `P2R`/`R2P`; negated `IADD` with carry, `.PO` and `.SAT`; `ISCADD` with `.CC` and a negated operand or with `AvgMode 3`; unsupported select, negation, saturation and extended modes on multiply, min/max and video operations; `LEA` negation of A and unsupported flag or predicate outputs; `SHR.BREV`; reserved boolean and permutation modes.
- **Floating-point arithmetic and conversions:** affected `.CC` operations and constant offsets from `0x8000`; double constant compares; cross-format `F2F` and `F2F.F32.F32` without integer rounding; non-F32 sources for `F2I`, F16/F64 results or 64-bit sources for `I2F`, and `.ABS`/`.NEG` on its smaller sources; unsupported integer narrowing, mixed-sign saturation and odd halfword selects in `I2I`; `.FMZ` on the affected single-precision and half forms, and the unsupported F32 source swizzles, merges, immediate or constant variants and reserved half modes listed per form.
- **Registers, interpolation and memory:** partial `MOV` lane masks, `MUFU.RCP64H`/`RSQ64H`, unmodeled `S2R`/`CS2R` registers including `GLOBALTIMER`, unsupported indexed, offset, sample or `.SC` `IPA` forms, a source predicate other than `PT` or non-flat constant interpolation, and register-based attribute addresses on `ALD`/`AST`. Also unsupported `CCTL`/`CCTLL`/`CCTLT` modes, `MEMBAR` invalidation, indexed/segmented `LDC`, `LD.CV`, `ST.WT`, generic load/store size 7 or extra predicate, 32-bit or `RZ` addresses on `LDG`/`STG`, and negative shared offsets with no base register.
- **Atomics and surfaces:** global atomic type 4, 32-bit addresses, `RZ` bases and `SAFEADD`; `RED` offsets with bit 19 set; shared 64-bit or `SAFEADD` operations; CAS `RZ` modes, `CAST`, generic aliases, shared 64-bit operations and overflowing tuples. Surface operations reject the listed formatted or reserved aliases, byte addressing, unsupported cache modes, non-32-bit image atomics, `INC`/`DEC`, sparse or trap modes, incomplete CAS pairs and partial formatted-store masks.
- **Textures:** affected `.NDV`, `.LC` and `.CL` modes, 3D arrays, sparse results, array LOD modes, `TEXS` depth compares with an explicit LOD or an array and an empty `TEXS` write mask, unsupported `TXD` dimensions and dynamic offsets, and `TXQ` queries other than header dimensions.
- **Explicit execution faults:** `BPT` trap-like modes report the source PC and word; `IDE`/`STP` report a privilege fault under the current policy. Some modes still need GM20B hardware confirmation. These lower to fault operations rather than remaining untranslated.

Use the form's individual row when filing a gap, and add a synthetic case to `gpus/sm53/tests/lowering.rs` or `flow.rs`. Compare with hardware before treating a reserved encoding as supported.

- Where: `gpus/sm53/src/lower/table.rs`, `gpus/sm53/src/lower/mod.rs` and the row for the affected form. Regenerate the table with `RELIFT_BLESS=1 cargo test -p relift-gpu-sm53 --test lowering` after changing a row.

### SM86 translator: guarantees the host cannot match (large; coordinate)

- Missing: some operations that depend on GPU features or ordering are rejected or reported in `HostReport::inexact`. For example, the memory-ordering path records guarantees that the selected host cannot represent. A translation that produces SPIR-V is not proof that it preserves results.
- Why: a shader can appear to work on one device and read or write different values on another.
- Where: `gpus/nv/src/translate/{host.rs,mem,denorm.rs,mufu.rs}`, `gpus/sm86`.
- Read first: `gpus/nv/README.md`; start with one named rejection or inexact case from the translator.
- Verify: add a known-answer program in `gpus/sm86/kat/`, check on a real GPU and lavapipe (`scripts/ci/mesh-kat.sh`), and validate the SPIR-V. Keep the stop or warning where the host cannot meet the guarantee.

### Shader scan: more containers (medium)

- Missing: `scan` handles NSO, SARC, UnityFS, Yaz0 and supported compressed streams. Other wrapped formats only reach raw shader and stream scans; a shader hidden behind an unknown encoding is missed.
- Why: the prebuilt shader list can be empty or incomplete even when the input contains shaders.
- Where: `guests/switch/shaders/src/scan.rs` (`scan_file`, `unwrap`, `unwrap_plain`, `streams`).
- Read first: the existing container dispatch, recursion limit and manifest diagnostics. Bring a documented format and a synthetic fixture to the issue.
- Verify: a valid synthetic container yields the expected shader hashes; a malformed one is reported, and the existing formats still scan.

### Vulkan forwarding gaps (medium each)

- Missing: external descriptor and platform-handle commands are not in the Switch forwarding table. The host-pointer import path can import buffer memory but excludes dedicated images. Debug callbacks during a guest Vulkan call are delivered, but callbacks on a driver thread with no guest call are only logged.
- Why: programs cannot exchange those native resources, some image mappings take a different path, and the guest does not receive every diagnostic callback.
- Where: `runtime/gpuapi/vk/{gen,vk_mem.c,vk_cb.c}`, `gpus/apigen/vkgen.toml`.
- Read first: `drop_optional_dedication`, the import-mode allocation test and `utils_tramp`.
- Verify: add one fixture per gap to `switch_vk_tests`: round-trip handle ownership, map and read an image allocation, and trigger a callback outside a guest call. Run on lavapipe and on a driver that offers the extension being tested.

### Linux 64-bit EGL forwarding: descriptor-taking extensions untested (small)

- Missing: descriptor translation exists for dma-buf attributes and EGLStream descriptor calls, but the EGL extension smoke test covers enumeration, platform displays and debugging, not those descriptor paths. `eglLockSurfaceKHR` is a separate gap: it stops because the bitmap is host memory outside the guest window.
- Why: a descriptor can appear valid on both ends but name the wrong file or have the wrong lifetime.
- Where: `runtime/gpuapi/lp64/egl_hand.c` (`tg64_egl_attrs_fd`, the stream thunks), `runtime/gpuapi/lp64/tests/gl64_check.sh`.
- Read first: the guest descriptor table and the 32- and 64-bit attribute-list paths for `eglCreateImage(KHR)`.
- Verify: export a synthetic texture as a dma-buf, pass a guest descriptor and import it back; check pixels and descriptor lifetime on a driver that supports it. Exercise EGLStream separately on a driver that offers it.

## 3. Runtime and hosts

PS4, partial — one 2026-12-29 app session (`r2-reuse.log`, SHA-256 `17b9d7f401b6d64084b3b5733cb8346e16c9e00f747b483ce8c9e319908d9b96`). After repeat initialization returned `0x8026000e`, a 512-frame 48 kHz stereo S16 main handle `20000005` started with zero timestamp. A single-port `sceAudioOutOutputs` returned 512 in 12,529 ns and the stamp read 2220084104. The next `sceAudioOutOutput` on the same handle did not return within the two-second deadline. The supervisor terminated the process. No permanent hang, scalar return, queue completion or reuse sequence was established. Relift does not reproduce a hang. In the preceding state group a standalone 256-frame scalar returned 256 and left zero; after playback and close, both main handles returned `0x80260001` without writing the time.

PS4, partial — one 2026-12-29 app session (`r2-modules.log`, SHA-256 `a811460b2dc7c38fac61013a7b89e177a9116c98df4d01d499427d46c42fedca`). `sceSysmoduleIsLoaded` returned `0x805a1001` for 0x0080, 0x008c and 0x008d in that order. This describes the observed app context only, not a clean boot. A ready bundled companion retains its own status; other absent PS4 IDs stop. Verify other dependencies and transitions before adding load or unload support. PS5 registration and invalid-ID policy are separate.

PS4, partial — one 2026-12-29 app session (`r2-system.log`, SHA-256 `5ba93bac728d170dbcfbd27be1e7e34e0a34265806d9d343717a22a3a898d88d`). `sceSystemServiceParamGetInt` returned zero and wrote a 32-bit 1 for language (1) and confirm (1000). Relift uses its language policy and a local confirm default of 1; neither value is universal. `sceSystemServiceGetDisplaySafeAreaInfo` returned zero, wrote 1.0f and preserved 128 reserved bytes under both fills. Other selectors, alternate settings, invalid destinations and reduced safe areas need measurement. PS5 selector 1000 still rejects valid output.

PS4, partial — one 2026-12-29 app session (`r2-user.log`, SHA-256 `3834893700d01b44fb18663f47d42a1dfc506c9614c4a5257571ee30e6ad23f2`). Before user-service initialization, `sceUserServiceGetInitialUser` and `sceUserServiceGetLoginUserIdList` each returned `0x80960002` twice with guarded, writable outputs. No user identifiers were logged. Output contents on failure, null destinations, initialization and post-login values remain unverified. PS4 does not bind initialization.

### PS4 RTC calendar validation (partial, opt-in only)

`sceRtcCheckValid` needs its own exact `RELIFT_ORBIS_ASSUME` entry. It validates one aligned 16-byte date without modifying it, returning zero, `0x80b50002` for null or `0x80b50008` through `0x80b5000e` for the first invalid field from year through microsecond. Other inaccessible or unaligned inputs stop. Measure native null, alignment, field precedence, leap days and microsecond boundaries. `sceRtcGetDaysInMonth` separately requires its exact name and takes signed 32-bit year and month. It assumes Gregorian lengths for years 1–9999, checks nonpositive years before invalid months, and stops above 9999. Measure native count widths, century years and range errors. No `sceRtcIsLeapYear` claim.

References for both models: [fpPS4, LGPL-2.1](https://github.com/red-prig/fpPS4/blob/04cefd43e6fddd1ab033e7980cd356d14c964905/src/ps4_libscertc.pas#L150-L185) (also 659–669 and 722–724) and [shadPS4, GPL-2.0-or-later](https://github.com/shadps4-emu/shadPS4/blob/d4d90f3e2d2ae4fe396c881f36c6590278020256/src/core/libraries/rtc/rtc.cpp#L33-L72) (also 584–599). These are not independent console measurements.

### PS4 RTC fixed units (partial)

`sceRtcGetTickResolution` returned 1,000,000 ticks per second twice on one PS4 (2026-12-29, `r2-rtc.log`, SHA-256 `a0cb8dc550ca099a25492ff07add0a963be8cd7baf7ffe81f9bb81ce3f0bca79`). All seven additions returned zero with matching guarded ticks at 62135596800000000 for separate counts 0, ±1, 0x100000001 and in-place +1. `sceRtcTickAddTicks`, `sceRtcTickAddMicroseconds`, `sceRtcTickAddSeconds` and `sceRtcTickAddMinutes` take a signed 64-bit count; `sceRtcTickAddHours`, `sceRtcTickAddDays` and `sceRtcTickAddWeeks` take a signed 32-bit count. The model reads one aligned 64-bit tick, scales the signed count, and writes one tick, including in place. It returns zero on success. A null argument stops unless that exact addition is in `RELIFT_ORBIS_ASSUME`, which enables the unmeasured `0x80b50002` result. It stops on an inaccessible or unaligned non-null pair, a magnitude beyond signed 64-bit scaling or a result outside unsigned 64-bit range.

[fpPS4, LGPL-2.1](https://github.com/red-prig/fpPS4/blob/04cefd43e6fddd1ab033e7980cd356d14c964905/src/ps4_libscertc.pas#L189-L252) (also lines 17, 637–640, 1799–1805 and 1822) and [shadPS4, GPL-2.0-or-later](https://github.com/shadps4-emu/shadPS4/blob/d4d90f3e2d2ae4fe396c881f36c6590278020256/src/core/libraries/rtc/rtc.cpp#L1048-L1089) (also lines 657–661, 1146–1177, 1233, 1249–1256 and `rtc_error.h:22`) agree on those units, widths, signed arithmetic and null errors. These are not independent console observations: [shadPS4 credits fpPS4 for library research](https://github.com/shadps4-emu/shadPS4/blob/d4d90f3e2d2ae4fe396c881f36c6590278020256/README.md#L201); the provenance of these particular functions is unclear.

Repeat the resolution check across revisions and exercise each addition at the representable boundaries. Check null operands separately. Overflow, underflow, unaligned operands and protected output require isolated evidence before extending the model. No PS5 behavior follows from these assumptions.

### PS5 RTC fixed units (partial)

[PS5 13.60](https://github.com/orbkit-dev/orbdata/tree/8ae46faa555b8ed32c384b4e7059694747d5f60d/measured/ps5/libSceRtc) and [PS4 11.00](https://github.com/orbkit-dev/orbdata/tree/8ae46faa555b8ed32c384b4e7059694747d5f60d/measured/ps4/libSceRtc) agree on the following `libSceRtc` exports. For each addition, `core.json` records use of the third integer register, `structures.json` shows a single eight-byte write through argument 0 and an eight-byte read through argument 1, both at offset zero, and `values.json` records 32-bit returns of zero and `0x80b50002`. The [typed PS5 entries](https://github.com/orbkit-dev/orbdata/blob/8ae46faa555b8ed32c384b4e7059694747d5f60d/names/ps5/libSceRtc.yaml#L43-L154) identify the null check, in-place operation, signed count and unchecked sum. They are static interpretations, not PS5 console runs. For seconds and minutes the width comes from the 64-bit multiply in those entries, not from the register-width table.

| Export suffix after `sceRtcTickAdd` | NID | Count | Ticks per unit |
| --- | --- | --- | ---: |
| Days | `NR1J0N7L2xY` | i32 | 86400000000 |
| Hours | `MDc5cd8HfCA` | i32 | 3600000000 |
| Microseconds | `XPIiw58C+GM` | i64 | 1 |
| Minutes | `mn-tf4QiFzk` | i64 | 60000000 |
| Seconds | `07O525HgICs` | i64 | 1000000 |
| Ticks | `AqVMssr52Rc` | i64 | 1 |
| Weeks | `gI4t194c2W8` | i32 | 604800000000 |

[`sceRtcGetTickResolution`](https://github.com/orbkit-dev/orbdata/blob/8ae46faa555b8ed32c384b4e7059694747d5f60d/names/ps5/libSceRtc.yaml#L260-L268) (`jMNwqYr4R-k`) takes no arguments. Both value tables give the sole 32-bit result `0xf4240` (1,000,000).

On PS5 the additions return the pointer error for either null tick and retain the low 64 bits on overflow. They stop for unaligned or inaccessible non-null operands. Repeat the guarded PS4 cases on PS5, including nulls, signed extremes, wrap and isolated misaligned accesses, before calling these complete. PS4 keeps its existing stops.

### Process time (PS4 elapsed; PS5 clock source unverified)

On one PS4, `sceKernelGetProcessTime` (`4J2sUJmuHZQ`) and `sceKernelGetProcessTimeCounter` (`fgxnMeTNUtY`) both advanced with elapsed time. The relift `process-clock-v1` probe on 2026-12-29 measured 1,001,413, 1,000,009 and 1,000,059 microseconds while sleeping, running one worker and running two concurrent workers. `sceKernelGetProcessTimeCounterFrequency` returned 1,593,767,905 Hz on that unit, not a universal constant. Capture SHA-256: `1c8ed6e18b2d5700d3f9dc810a9ad49bf8f08393f847b7dce976f31cfa622281`. Relift uses elapsed guest nanoseconds for its counter at 1 GHz and the same origin for PS4 process microseconds and audio submission times. Guest pause freezes both by policy. The measurement did not establish when audio hardware stamps a submission. PS5 still returns host process CPU microseconds including kernel time.

- CPU reading: [orbdata, Unlicense](https://github.com/orbkit-dev/orbdata/blob/6f2b242497671257e39bf245f4ff9313248c428d/names/libkernel.yaml#L86-L94) describes CPU time but cites a library reading, not a timed run. PS4 [fpPS4, LGPL-2.1](https://github.com/red-prig/fpPS4/blob/04cefd43e6fddd1ab033e7980cd356d14c964905/kernel/ps4_time.pas#L329-L339) counts [only process user time](https://github.com/red-prig/fpPS4/blob/04cefd43e6fddd1ab033e7980cd356d14c964905/sys/sys_time.pas#L176-L187), not user plus kernel.
- Elapsed reading: PS4 [Kyty, MIT](https://github.com/InoriRus/Kyty/blob/4733b7e1c91b10554a52007903d74dc76c39a230/source/emulator/src/Kernel/Pthread.cpp#L2403-L2416) uses its [loader timer](https://github.com/InoriRus/Kyty/blob/4733b7e1c91b10554a52007903d74dc76c39a230/source/emulator/src/Loader/Timer.cpp#L26-L42); [shadPS4, GPL-2.0-or-later](https://github.com/shadps4-emu/shadPS4/blob/d4d90f3e2d2ae4fe396c881f36c6590278020256/src/core/libraries/kernel/time.cpp#L661-L673) uses uptime. PS5 [AnyPS5, GPL-2.0](https://github.com/boykopovar/AnyPS5/blob/07f875cddafae1363592d1214f6f4483a786cd5b/core/libs/prx/libkernel/Time/Time.cpp#L747-L758) scales monotonic elapsed time. The [PS5 orbdata entry](https://github.com/orbkit-dev/orbdata/blob/4d899a8687592a2d0a50ca5fd6f002dfd1677b67/names/ps5/libkernel.yaml#L56-L64) identifies clock 15 and microseconds, not whether sleep counts. These implementations are not console observations.
- Measure PS5 separately. Capture both clocks and counter frequency around one second asleep, one busy worker and two concurrent busy workers. Elapsed microseconds should track normalized counter deltas throughout; CPU time should barely advance asleep and may approach twice elapsed with two scheduled workers. Record actual intervals, thread progress, firmware and pause behavior before changing either clock. A PS4 result cannot settle PS5.

### PS4 libSceNgs2 (missing)

Relift has no bindings for this mixer. [shadPS4 `d4d90f3e`, GPL-2.0-or-later](https://github.com/shadps4-emu/shadPS4/blob/d4d90f3e2d2ae4fe396c881f36c6590278020256/src/core/libraries/ngs2/ngs2.cpp#L421-L460) identifies the exports, not their console behavior. Measure `sceNgs2SystemQueryBufferSize` with guarded outputs, then `sceNgs2SystemCreate` and `sceNgs2SystemDestroy` with the reported allocation. Record rack lifetimes (`sceNgs2RackCreate`, `sceNgs2RackDestroy`) and compare `sceNgs2SystemRender` before and after `sceNgs2VoiceControl` with one authored voice. Check return codes, write spans and rendered samples separately. AudioOut acceptance cannot establish mixing behavior.

### PS4 ATRAC9 output precision (partial, cause unknown)

Two authored 48 kHz mono signals used `fe7007f0` (64-byte frames, four per superframe). PS4 consumed 256 bytes and wrote 2048 bytes of signed 16-bit PCM with status `0x18` and detail zero. The first signal matched all 2048 bytes across separate V3 and V4 launches. Against the shared decoder, 101 and 146 of 1024 samples differed respectively. The largest absolute difference was 4 in each capture; every difference above 1 fell at zero-based frame offsets 127–128 for the first signal and 127–129 for the second. This is an observed limit on two inputs, not a tolerance guarantee or bit parity.

Final rounding, floating-point width and the tested transform, window and spectral-bias models did not predict the second capture. To settle it, isolate the native intermediate precision or transform with independently authored signals that vary sign, scale and position. Verify a fixed model against unseen PCM, including overlap across superframes, before changing the shared decoder. No PS5 result follows from these PS4 captures.

### PS4 AJM raw batch interface (partial, more console probes needed)

PS4 `sceAjmModuleRegister` and `sceAjmModuleUnregister` (`Wi7DtlLV+KI`) are partial. With no live instance or outstanding ticket, unregistering registered ATRAC9 clears the registration and returns zero. [fpPS4, LGPL-2.1](https://github.com/red-prig/fpPS4/blob/04cefd43e6fddd1ab033e7980cd356d14c964905/src/ajm/ps4_libsceajm.pas#L110-L239) and [shadPS4, GPL-2.0-or-later](https://github.com/shadps4-emu/shadPS4/blob/d4d90f3e2d2ae4fe396c881f36c6590278020256/src/core/libraries/ajm/ajm_context.cpp#L57-L77) agree on idle removal. This does not extend the one-instance lifetime. An idle duplicate registration returns `0x80930009`; removing an absent codec returns `0x8093000a`. Neither changes state. See [fpPS4 error words](https://github.com/red-prig/fpPS4/blob/04cefd43e6fddd1ab033e7980cd356d14c964905/src/ajm/ajm_error.inc#L11-L12) and [shadPS4 error words](https://github.com/shadps4-emu/shadPS4/blob/d4d90f3e2d2ae4fe396c881f36c6590278020256/src/core/libraries/ajm/ajm_error.h#L14-L15). Confirm both idle errors independently on hardware. On PS4 (2026-12-29), a live ATRAC9 instance with flags `0x409` refused duplicate registration with `0x80930009` and removal with `0x8093000d` before any job (`a5-live.log`, SHA-256 `567dabbf66c3fe962d725ef4dd01db4dc379156102c919f2686fc68534ba98db`) and during baseline initialization (`a5-queued.log`, SHA-256 `e8f2060237f4b917cd4f7daeafba1ba40ce41f5a243b92ed28b82f15eb7680b9`). Polls bracketing those calls returned `0x8093000f`; the finite wait succeeded with zero result and detail. Relift allows one additional pending poll after the busy refusal, not a guarantee about completion time. Measure other flags, codecs, unpolled jobs and completed initialization separately. For stale IDs, open two distinct contexts concurrently, finalize one, then test its old ID before allocating again, with the other as a control. The failed `a5-stale.log` (`f81e935a3adfb43e04215677a116be1a77dd435d87f7de04dc0d41f82eb728b3`) reused `0x11` before the test; it proves no stale result. PS5 duplicate registration and unregister remain named stops; measure register, unregister, repeat, re-register and finalize independently there.

PS4 `sceAjmFinalize`, `sceAjmInstanceDestroy`, ATRAC9 register with reserved zero and ATRAC9 unregister return `0x80930002` for an unknown context without touching the current session. See [fpPS4, LGPL-2.1](https://github.com/red-prig/fpPS4/blob/04cefd43e6fddd1ab033e7980cd356d14c964905/src/ajm/ps4_libsceajm.pas#L110-L360) and [shadPS4, GPL-2.0-or-later](https://github.com/shadps4-emu/shadPS4/blob/d4d90f3e2d2ae4fe396c881f36c6590278020256/src/core/libraries/ajm/ajm.cpp#L232-L397), error tables above at lines 4 and 7 respectively. Verify by finalizing twice and retrying those calls against the old ID with a new live context. For `sceAjmInstanceCreate` the sources disagree on whether the output changes before rejection: use a guarded nonzero word and record both status and bytes. Repeat independently on PS5.

Only one fresh PS4 context, one ATRAC9 instance and a single control or decode per batch are modeled. The measured control uses `fe7007f0` plus a zero word, instance `0x409`, flags `0x6001`, result size 8. Its isolated changes (`fe7007e0`, instance 9, flags `0x4001`, result 64) succeeded; `fe700590` alone returned `80000004/fffe7960`. The old `fe700580` with instance 9, flags `0x6001`, result 64 returned `80000004/0` for four input bytes and `80000004/fffe7960` for eight. Four more isolated changes on PS4 (2026-12-29) kept the baseline instance, flags and sizes. `fe7005f0` and `fe7009f0` returned zero result and detail (`a5-small.log` SHA-256 `1620169401eac0be3415e51f1add1e410a248e7355d54eba8cdb301b660fb5b5`, `a5-large.log` `c93ef0ecc19b68c6064aea26bfd058b2b8db0f248a3b5e3e134127ff7288395f`). `fe7007d0` and `fe700810` returned `80000004/fffe7960` (`a5-narrow.log` `c2a5476bf95dee42d61c5be7b6ad4287c8c445ba224cbb31e9d76c1ce97774c5`, `a5-wider.log` `30e3ea0a0ec8ab3d3458e408460aa8620eaca38076780a3eb446bac3fce353fc`). These are initialization results only. Test intervening frame widths, combined flag changes and actual decode separately. Only baseline accepts up to two consecutive single-superframe batches. On PS4 (2026-12-29, `a5-long.log` SHA-256 `370ac76aca5504ea8062e73747c903b85610445e14cfc14660e22b69ec64efdd`), each consumed 256 bytes and wrote 2048 bytes of mono S16. The sample count at offset 16 advanced from 1024 to 2048. The authored input has 1536 samples, zero except +16000 at 900, −7000 at 1010 and +1200 at 1100, encoded at 96000 bps with the same encoder below. Relift retains the decoder across both jobs. Compared with a continuous host decode, the largest absolute PS4 differences were 2 and 3 S16 units respectively. Measure longer runs, reset and counter rollover before extending the limit. Status `0x18` here describes exhausted input and full output, not general success. The test impulse is authored (sample 64 = 24000 of 512, other samples zero); encoded with [at9codec by Slyfalco](https://github.com/Slyfalco/at9codec/tree/4f22d05c7978867ea004c5ee3a954582ebe1e05f), MIT with attribution, no encoder code included.

The probe masked every header word. The builders leave the caller's zero bytes visible, advance by 48, 64 or 96 bytes and retain one job outside guest memory. Reads of those bytes cannot be detected. Only the same arena, extent, contents and input are accepted at `StartBuffer` (priority 40); another append replaces the job. Copies, changed bytes and unmatched submissions stop. Rewrites restoring identical bytes at the same address are indistinguishable. The observed poll, finite 250 ms wait and collected-ticket sequence is modeled, not timing. Extra sideband bytes and masked error fields are not reproduced. No general serialization, arbitrary split jobs, cancellation or PS5 extension is implied.

Further evidence needed: Public sources agree on parts of the call ABI, not the Control/Run serialization, queue semantics or ATRAC9 result publication. The [shadPS4 model](https://github.com/shadps4-emu/shadPS4/tree/d4d90f3e2d2ae4fe396c881f36c6590278020256/src/core/libraries/ajm) is a candidate, not a console result. [fpPS4](https://github.com/red-prig/fpPS4/blob/04cefd43e6fddd1ab033e7980cd356d14c964905/src/ajm/ps4_libsceajm.pas#L380-L484) supplies mostly stubs, and [BackSound](https://github.com/Mikadolebg/BackSound/blob/8e08bebf0e719382224eb97c106c8d0d63f5b4a1/daemon/decoder_ps4.c#L212-L251) exercises a different codec. Use a PS4 user-mode fixture, an aligned arena with canaries, and an authored ATRAC9 input. Record return values, changed bytes and arena-relative pointers. Never dump firmware, addresses of unknown provenance, or third-party application data.

| PS4 call | Independent probe |
| --- | --- |
| `sceAjmBatchJobControlBufferRa` | After baseline initialization, `a5-reset.log` (`e11e7d7517cd4fbd5eb6dfd285190338a70d2bedcae7488da7b5cac685636e98`) advanced 48 for flags `2001` hex, a non-null input with length zero and 64 output bytes. Wait returned result/detail zero but changed the tail beyond those words. Repeat with two fills and compare decoding after reset against a fresh instance and a continuous decoder. Measure the count and every changed byte before modeling reset. |
| `sceAjmBatchJobInlineBuffer` | PS4 only (`stlghnic3Jc`), aligned cursor and disjoint buffers. For 11 bytes, `a5-inline.log` (2026-12-29, SHA-256 `39491f45bc788bab0126c53f890d4c0063f8fa64659615f289e54c64a95fd70c`) gave first words `00000007` and `5a5a5a47` for zero and `5a` fills, padded size 16, payload at +8, cursor +24, padding unchanged. [fpPS4, LGPL-2.1](https://github.com/red-prig/fpPS4/blob/04cefd43e6fddd1ab033e7980cd356d14c964905/src/ajm/ps4_libsceajm.pas#L399-L409) supports preserving the upper bits; [shadPS4, GPL-2.0-or-later](https://github.com/shadps4-emu/shadPS4/blob/d4d90f3e2d2ae4fe396c881f36c6590278020256/src/core/libraries/ajm/ajm_batch.cpp#L406-L419) agrees on offsets but clears bits. Vary lengths, header bits, unaligned cursors and optional outputs before extending; not a submitted job. |
| `sceAjmBatchJobRunBufferRa` | Compare a third contiguous superframe and a reset stream against continuous and fresh host decoders. Inspect the cumulative count and output at each wait. |
| `sceAjmBatchJobRunSplitBufferRa` | PS4 only (`7jdAXK+2fMo`). Two arrays of 16-byte address/length pairs, per [shadPS4, GPL-2.0-or-later](https://github.com/shadps4-emu/shadPS4/blob/d4d90f3e2d2ae4fe396c881f36c6590278020256/src/core/libraries/ajm/ajm.cpp#L94-L129) and [fpPS4, LGPL-2.1](https://github.com/red-prig/fpPS4/blob/04cefd43e6fddd1ab033e7980cd356d14c964905/src/ajm/ps4_libsceajm.pas#L380-L445). On PS4 (2026-12-29, `a5-split.log` SHA-256 `3b491a8f7ad8d5a76f21c31b61d46456bdfb0b9c9040b6dc1992636781910dd0`), the first baseline job split 17+239 input bytes into 768+1280 output bytes, advanced 96 bytes, and matched the contiguous capture (`a5-base.log` `b5fa6e26306c497f5feb84cf5a6871ca17a8408be867928234f8362166d54511`) after joining PCM. Only that shape is supported. Relift requires disjoint buffers and unchanged descriptors through wait. Test other cuts, counts, descriptor lifetime, overlap and subsequent frames before extending. |
| `sceAjmBatchStartBuffer` | On PS4 (2026-12-29, `a5-start.log` SHA-256 `7134e56d2dfd3e4a1de5a35609b99b85d7e4c4f664db57467a5d002df04b120a`), submitting the unchanged baseline control at priority 40 with zero length returned `80930005`; context `ffffffff` with length 48 returned `80930002`. Both wrote ticket `ffffffff`. The valid retry on the same arena completed with result and detail zero. Measure combined failures, other lengths and priority separately. The length high word and masked error fields remain unresolved. A byte copy of the 48-byte control succeeded in `a5-copy.log` (`b27a5123128b39037cbdaa3cc14ebe80751df757429a0c6181c188a291472b6e`). Compare the copy with a blank arena and independently changed original before submission; distinguish header fields from pointers. Relift's zero placeholder cannot identify a clone. |
| `sceAjmBatchWait` | On PS4 (2026-12-29, `a5-wait.log` SHA-256 `566fc02d524a17dde0543eb2c2474bea5cfde9537b810e42dc4fd2d5527c7f79`), polling `ffffffff` on a fresh `0x409` ATRAC9 instance before building a job returned `80930004`. The subsequent baseline control polled `8093000f`, completed at timeout argument 250 with return zero and then polled `80930004`. Test other tickets, nonzero timeouts and active jobs separately. Masked error words remain unknown; pending is not guaranteed. |
| `sceAjmBatchCancel` | One PS4 (`a5-cancel.log`, SHA-256 `7bc0771dfc8c92a0b01ea497a1235b07d4f8d4b654d24a9ff4714b1bdb589d35`) returned `80930004` for ticket `ffffffff` before the first control on a `409` hex ATRAC9 instance. A sibling context was open; [shadPS4, GPL-2.0-or-later](https://github.com/shadps4-emu/shadPS4/blob/d4d90f3e2d2ae4fe396c881f36c6590278020256/src/core/libraries/ajm/ajm_context.cpp#L37-L45) corroborates per-context lookup. Only this target refusal is modeled. A later cancel succeeded with wait `80930017`, untouched output and a successful sibling. Compare queued and completed tickets with pending polls and independent PCM guards before modeling cancellation. |
| `sceAjmBatchErrorDump` | After zero-length submission, `a5-dump.log` (`f9e5e7d03225bd28b87f09c1d86a99c56fa64a6e32a4bbf01574203f922502a5`) completed with zero visible fields and masked pointer slots. Use two fills and a nonempty failing descriptor; record byte write masks, pointer presence, arena-relative offsets and return behavior. |

### PS5 companion startup and failed-start cleanup

The loader treats explicitly required but unavailable companions as a startup error. An unmatched bare system name may instead use HLE. A required `/app0/sce_module/` path without an exact identity remains unresolved; the loader does not infer a module from its basename. Plaintext files only. The [ELF gABI](https://gabi.xinuos.com/elf/08-dynamic.html) informs dependency order, shared-object preinit exclusion and reverse fini arrays before DT_FINI. On failed startup, relift unwinds only completed companions in reverse completion order. This is a loader policy, not a PS5 measurement. `_exit` and pending guest termination do not invoke these callbacks. Normal libc finalization and general module unload remain unverified. On authorized hardware measure separate init/array and fini/array markers, including failed dependencies, callbacks entering other modules, return registers, TLS access, and normal exit versus `_exit`. Keep ambiguous initializer ownership refused until measured.

### PS5 AudioOut2 refusals and decoder jobs

- [obSCEne `de5efc40`, PS5 12.40](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261018-gt14-census.log#L105-L240) (MIT OR Apache-2.0), `src/probe/sections/base.c:548–557,862–909,1008–1024,1081–1121`: on context zero, Push of 1024 zero bytes with count zero or one returned `0x80268001`. The probe prefers `aII9h5nli9U` but can fall back to another binding; it did not log the chosen address. No alternate alias is enabled. SpeakerArrayCreate (`+k91hoTuoA8`) with two 64-byte zero blocks failed identically 33 times without changing the eight-byte output, then failed with null output.
- Measure a successful speaker array with guarded parameters, result and lifetime. Record the resolved Push import, port and context setup, valid PCM descriptors, queue depth and clock before and after each Push and Advance through underrun and backpressure. Two zero Advance returns and one observed queue transition from zero to one do not specify pacing or playback.
- PS5 AJM: capture guarded Initialize, DecodeSingle, Decode and DecodeSplit job bytes, cursor deltas, return and detail words before submission and after Start and Wait. For ATRAC9 vary four versus eight configuration bytes and single versus complete superframes. For MP3 use a self-contained frame followed by a reservoir-dependent frame. For AAC compare raw plus explicit configuration with ADTS, recording profile and SBR rate. Measure consumed and written bytes, cumulative samples, frame count, and PCM against each authored source. Neither PS4 results nor compatibility-project layouts establish these PS5 results.

### PS5 AudioOut2 local main output

- **Partial, opt-in only:** [SharpEmu’s port label](https://github.com/sharpemu/sharpemu/blob/a4d3125bed65257fc8492ebecb92fb7c1a456e40/src/SharpEmu.Libs/Audio/AudioOut2Exports.cs#L94) identifies type 3 as the controller speaker, not a PS5 measurement. [Local routes and timing](runtime/guests/orbis/AUDIO.md#output-routes-and-pacing-local-model-not-console-timing) describe `AudioOut2PadSpeaker` and the separate `AudioOut2DiscardPeripheral` permission. No new descriptor shapes. We have one host controller stream, not per-user devices or measured connection state. On PS5 compare authored mono impulses with isolated main output, multiple ports, connected/disconnected pad, headset and muted speaker. Guard state writes, record return codes, both Push flags, queue depth, Advance and drain times. Types 4 and 6 still have no output. PS4 legacy type 4 cannot establish this ABI.

- Measured, unchanged: the obSCEne PS5 12.40 probe above supplies the empty-request refusals. The same firmware probe shows context zero after context setup and reports a main-port create with format `0x800`, 48 kHz, flags 2 (`de5efc40`, `base.c:712–724`, `gt14-census.log:67–69`). These calls do not establish output samples, port lifetimes or blocking behavior.
- Compatible source: the MIT OR Apache-2.0 obSCEne source above documents its probe call shapes and guarded capture, not the streaming model. KytyPS5 `d3e325159` is GPL-2.0 and is not a compatible source; the channel ordering, port records and latency choices are local inferences, not verified console behavior.
- Each of `sceAudioOut2ContextAdvance`, `sceAudioOut2ContextDestroy`, `sceAudioOut2ContextSetAttributes`, `sceAudioOut2GetSpeakerInfo`, `sceAudioOut2PortCreate`, `sceAudioOut2PortDestroy`, `sceAudioOut2PortGetState`, `sceAudioOut2PortSetAttributes`, `sceAudioOut2Set3DLatency`, `sceAudioOut2SpeakerArrayDestroy`, `sceAudioOut2UserCreate` and `sceAudioOut2UserDestroy` requires its own exact `RELIFT_ORBIS_ASSUME` entry for the local model. After initialization, [all-zero](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/src/probe/sections/census.c#L605-L621) [UserCreate](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261014-004800.log#L17971-L17986) and [UserDestroy](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/reports/hardware/report-20261014-004800.log#L17497-L17508) return their observed errors without creating or destroying any user. Probe nonzero selectors and invalid nonzero handles separately. `sceAudioOut2ContextPush` and `sceAudioOut2SpeakerArrayCreate` likewise require their own entries for behavior beyond the measured refusals. No alternative Push binding is enabled.
- Local inference: one context at handle zero, a 256-frame grain, selectors 1/255, at most four live main ports, one shared real 48 kHz stereo stream, little-endian port records, attribute 0 PCM pointer and attribute 1 gain, and saturating mixed PCM. Stereo float/S16 and 7.1 float inputs are admitted; the latter uses half-gain center/side/rear and no LFE. Push allows one grain of lead before submission; Advance and final port destruction drain by the shared audio clock. Live concurrent queries are allowed during a drain; conflicting queue changes report busy. The shared opener uses a silent, paced fallback when audio is unavailable. A stalled device switches the current stream to silent audio-clock pacing rather than stopping the guest. Measure exact guest record extents, returns, mixed output, clock phases, queue depths and concurrent return order on the console before relying on this model.
- **Partial, opt-in only:** [KytyPS5 `audio.h:42–58`](https://github.com/KytyPS5/KytyPS5/blob/d3e325159e5ce6cdb580c6f6b360430489fd0cda/src/libs/audio.h#L42-L58) and [SharpEmu `AudioOut2Exports.cs:49–55`](https://github.com/sharpemu/sharpemu/blob/a4d3125bed65257fc8492ebecb92fb7c1a456e40/src/SharpEmu.Libs/Audio/AudioOut2Exports.cs#L49-L55) are emulator references for field facts, not console measurements. We infer a positions pointer, a 32-bit count, a 3D byte and three padding bytes, a work pointer, a 64-bit byte size and a correction block. In addition to the original null-positions, zero-tail shape, `sceAudioOut2SpeakerArrayCreate` admits two readable XYZ triples, zero 3D and padding, `0xad40` writable and readable work bytes and correction type zero. The stereo model does not render the positions. [KytyPS5 `audioSpeakerArray.cpp:52–59`](https://github.com/KytyPS5/KytyPS5/blob/d3e325159e5ce6cdb580c6f6b360430489fd0cda/src/libs/audioSpeakerArray.cpp#L52-L59) uses the gain for type one. We warn once on nonzero inactive payload and do not interpret it. On PS5 guard the descriptor, position pairs, work area and result; vary each field independently, including padding, gain, reserved bytes, third argument and truncated position spans. Compare returns, writes, handle lifetime and output with known positions, 3D and correction controls.
- Local inference: speaker info and port state return fixed stereo records; two-speaker arrays track the supplied work-buffer handle only. Context attributes 1/2 are validated without applying effects. Accepted 3D latency selectors leave stereo timing unchanged. Probe each with two fills and guard bytes, supported and unsupported values, varying output configurations and pending/idle streams. Measure array allocation and teardown plus the speaker-info and state fields and their exact write spans.
- In the measured context shape the opt-in object route accepts selector 255, type and format `0x100`, 48 kHz, flags zero. [Probe and limitations](runtime/guests/orbis/AUDIO.md#audioout2). Other selectors for that route, peripheral ports in this context and ambisonic attribute 8 on main ports still stop. `orbis_ps5_audio2_object_ports_use_shared_stereo_projection` checks the handle sequence, speaker prefix, null source refusal and a local mono impulse through the shared stereo projection. The component numbering, zero spread, gains and PCM are a host model, not PS5 HRTF or speaker-array measurements. Measure each channel independently at the console before promoting it.

### PS5 AJM batch initialization (small, needs a console probe)

- Evidence conflicts: KytyPS5 `d3e325159` [`src/libs/ajm.cpp:31–44,82–85,741–755`](https://github.com/KytyPS5/KytyPS5/blob/d3e325159e5ce6cdb580c6f6b360430489fd0cda/src/libs/ajm.cpp#L741-L755) and SharpEmu `0d1edf0f` [`src/SharpEmu.Libs/Audio/AjmExports.cs:15–21,481–514,1966–1971`](https://github.com/sharpemu/sharpemu/blob/0d1edf0fc0492b641e635425578e172fcde6fb34/src/SharpEmu.Libs/Audio/AjmExports.cs#L481-L514) model a 40-byte output record and `0x80930005` for null arguments. [Orbistoun `libSceAjm.toml:75–101`](https://github.com/project-oops/Orbistoun/blob/0ddd668c60d10213f690136690f892f60d7b55aa/crates/orbistoun-hle/data/knowledge/libSceAjm.toml#L75-L101) instead cites an obSCEne capture (`reports/hardware/20261015-164000-eboot.log:11333–11355`) that reportedly changed the arena's first 32 bytes and wrote an address to a separate output slot. It also reports a 56-byte decode job and unchanged PCM before submission. The exact cited capture is absent from the public revision and its path history, so its firmware and changed-byte counts are unverified. The [original ai02 probe](https://github.com/project-oops/obSCEne/blob/85cb27c273c049592cca2c078379c416e43dd3e2/src/probe/sections/os.c#L1675-L1736) reads back live buffers after guarded calls, not preset outcomes. It binds the same `libSceAjm` NIDs (`MmpF1XsQiHw`, `39WxhR-ePew`): initialization passes an eight-byte out slot, and decode omits the seventh argument. The 56-byte extent appears in a source comment, not a probe counter. Other public probes' firmware tags cannot identify this capture. Until the write extents and call boundary are reconciled, initialization and decode remain named stops by default.
- Local comparison only: `RELIFT_ORBIS_ASSUME` accepts comma-separated exact import names. The PS5 Opus experiment requires separate opt-ins for registration, instance creation, each batch builder, start, wait and teardown. `sceAjmInitialize` remains partial. Only its own exact entry allows the full 64-bit value 4 with a writable destination. This reuses the zero-option allocator without assigning bit 2 any effect. [KytyPS5 `ajm.cpp:631–638`](https://github.com/KytyPS5/KytyPS5/blob/d3e325159e5ce6cdb580c6f6b360430489fd0cda/src/libs/ajm.cpp#L631-L638) and [SharpEmu `AjmExports.cs:188–199`](https://github.com/sharpemu/sharpemu/blob/a4d3125bed65257fc8492ebecb92fb7c1a456e40/src/SharpEmu.Libs/Audio/AjmExports.cs#L188-L199) tolerate opaque options; [Orbistoun `ajm.rs:47–55`](https://github.com/project-oops/Orbistoun/blob/0ddd668c60d10213f690136690f892f60d7b55aa/crates/orbistoun-audio/src/ajm.rs#L47-L55) rejects them. None proves bit 2. The [obSCEne probe](https://github.com/project-oops/obSCEne/blob/de5efc406319ade18df00654025494804405a7fb/src/probe/sections/os.c#L1413-L1441) tests zero. Compare 0, 4, adjacent bits and combinations on PS5, with guarded four-byte IDs and null destinations, checking first and repeat returns, allocation, module registration, job results and teardown. The provisional 40-byte record, cursor charges, flags, status fields and synchronous completion are not console measurements. Measure pending versus completed waits and split output with independent guards before relying on these behaviors.
- [KytyPS5 `opus_decoder.h:11–125`](https://github.com/KytyPS5/KytyPS5/blob/d3e325159e5ce6cdb580c6f6b360430489fd0cda/src/libs/ajm/opus_decoder.h#L11-L125) and [SharpEmu `AjmOpusDecoder.cs:53–290`](https://github.com/sharpemu/sharpemu/blob/0d1edf0fc0492b641e635425578e172fcde6fb34/src/SharpEmu.Libs/Audio/AjmOpusDecoder.cs#L53-L290) describe the 12-byte channel/rate/mapping prefix and little-endian length-prefixed packets. The adapter uses only family zero, mono or stereo at 48 kHz, through the existing BSD-licensed libopus backend. Without it, opted-in creation stops before decoding. Larger records, other mappings and partial-output buffering need separate tests. The exact-name `sceAjmBatchJobDecodeSingle` experiment admits one length-prefixed packet and writes only the first 24 result bytes (compatibility layouts in KytyPS5 `ajm.cpp:46–65,833–887` and SharpEmu `AjmExports.cs:929–944,1342–1354,2029–2054` cited above). Neither that extent nor the 64-byte charge, partial-input and insufficient-room flags or retry behavior are measured. Probe two packets and a packet with trailing bytes separately; neither is accepted as a single job here.
- Probe: On an authorized PS5 run an authored executable with a guarded arena and guarded unaligned 40-byte info region. Check the exact write span and unchanged arena, then vary null arguments, zero capacity, overlap, and a non-writable final info byte separately. Compare the signed result and both guards. This proves no job format or completion rule; builder, submit and wait remain separate gaps.

### ATRAC9 superframe coverage and polarity (medium)

- Missing: relift accepts superframe indices 0 and 2 only. Rejecting 1 and 3 is
  an implementation limit, not a claim about the format. LibAtrac9 and FFmpeg
  give opposite polarities on two authored mono signals. Neither is treated as
  the authority for absolute polarity.
- Start: `runtime/host/atrac9_lib.c` and `runtime/core/tests/test_atrac9.c`.
  After a parse failure the next valid packet starts with empty overlap history.
  AJM must report the error, not deliver silence.
- Check: compare both signed waveforms to a published reference or a measured
  decoder capture of the same authored input. Exercise reset, interleaving and
  a truncated final frame before extending the accepted index range.

Every runtime stop that exits with status 70 now writes a stop report. The [stop guard](scripts/ci/runtime-stops.py) checks the exit paths, and child-process tests check the reports. The address-table guard-slot gap below limits how much address detail a report can contain, not whether one is written.

- Linux programs on Windows hosts: attribute lists are empty, and extended-attribute reads and changes return `EOPNOTSUPP`. `mkdir` ignores the requested mode, `chmod` only changes the read-only attribute, the `readlink` backend always returns `EINVAL`, `access` checks existence and the read-only attribute rather than POSIX permissions, `chdir` reports host errors as `ENOENT`, and `RENAME_EXCHANGE` uses three moves rather than one atomic exchange. See `runtime/guests/linux/{hostfsx_win,hostio_win,hostfs2_win}.c`.

### Switch NVN: a target-less draw that something observes (small, needs a source)

- Missing: A console example of a draw with no target, viewport or scissor that has an observable effect. The replacement stops when it cannot infer a render area from any of the three.
- Why: the default render area of a fresh console queue is needed to run the draw without guessing, which could change counter results.
- Where: `runtime/guests/switch/nvn/nvn_draw.c` (`nvn_draw_unobservable`, `draw`) and `runtime/guests/switch/nvn/nvn_vk.c` (rendering setup).
- Read first: the queue initialization command stream, or a hardware trace of a fresh queue.
- Verify: draw without attachments on a fresh queue and compare sample and primitive counts with a console result.

### Windows: restore idle protection after a short sleep (small)

Windows can cancel a game's system-idle request when the user chooses Sleep. The SDL loop refreshes it once after a gap longer than ten seconds, but a shorter sleep can leave it inactive until the game is paused and resumed. If a replacement observes real resume events, verify that it reacquires only during unpaused play and never intercepts a suspend request. The existing Windows power-request probe verifies the request, not a sleep transition.

### Windows arm64: cross-built programs are not run in the cross job (medium)

- Missing: `.github/workflows/cross.yaml` builds Game Boy, GBA, N64, DS and Master System fixtures for Windows arm64. The run step is only enabled for Windows x64 under Wine.
- Why: an arm64 ABI or runtime fault can pass a compile-only job.
- Where: `.github/workflows/cross.yaml`, `scripts/ci/gbcross.sh`, `runtime/core/{fiber_aarch64.S,crash_win.c}`.
- Read first: the native arm64 Windows ABI, especially x18 and the TEB, and the existing x64 run harness.
- Verify: run a cross-built arm64 fixture and the portable runtime tests on an arm64 Windows runner; check exit status and guest output.

### Windows: Switch shared memory (large)

- Missing: the Windows path creates the shared object with `CreateFileMappingW` and maps a host view, but `vm_map_shm_c` still returns `-1` instead of putting an alias at the requested guest address.
- Why: Switch programs that map those objects cannot use shared memory.
- Where: `runtime/core/vm.c` (`rl_shm_create`, `vm_map_shm_c`), `runtime/guests/switch/kmem.c`.
- Read first: `VirtualAlloc2` placeholders and `MapViewOfFile3`; separate the Windows view alignment from the protection-page size in `docs/abi.md`.
- Verify: run the shared-memory cases in `switch_tests`; test alias visibility, unmap and address reuse under Wine and on Windows.

### Windows: more of the runtime test suite (medium)

- Missing: `make portable` builds the crash, fiber and scheduler programs; the full layer suite still uses a test runner with `fork` and `waitpid`. `RELIFT_TEST_NOFORK` changes the run, not the POSIX build dependency.
- Why: the layer tests that cover guest memory and services do not protect the Windows runtime build.
- Where: `runtime/core/tests/runner.c`, `runtime/Makefile` and the cross job.
- Read first: the runner's one-test mode and crash-status checks; separate genuinely POSIX cases from portable ones.
- Verify: build and run the portable layer tests under Wine or on Windows, including a deliberate failure that the runner reports correctly.

### Faults in an address table's guard slot are known only modulo 2^36 (small once precise faults exist)

- Missing: empty address-table slots alias one 64 GiB guard slot. `rl_fault.guard_slot` marks the address as partial; the original slot cannot be recovered from the host address. Slot 0 and slots that have a mapping are not affected.
- Why: a report for a stray pointer cannot tell the reader its full guest address.
- Where: `runtime/core/vm.c` (`rl_vm_slots_init`), `runtime/core/fault.c` and the shared precise-fault work.
- Read first: the address-table layout and `an_address_table_space_maps_two_far_slots_and_faults_exactly_in_them`.
- Verify: fault at the same offset in two unmapped slots and report two full guest addresses; keep the existing exact results for the allocated slots.

### Windows: commit accounting (small, check first)

- Missing: a measurement of committed memory on a large, lightly used guest reservation. `os_protect` first calls `VirtualProtect`; on failure it commits the entire requested range before trying again.
- Why: a large guest mapping may consume commit space before the process touches most of it.
- Where: `runtime/core/vm.c` (`os_protect`, `rl_vm_set`) and the Windows cross tests.
- Read first: the Windows reservation and commit rules; measure reserve and map separately.
- Verify: reserve and map 4 GiB, touch one page, and record process commit after each step. Do not change the implementation before measuring the actual cost.

### macOS x86-64: run the cross-built fixtures (medium)

- Missing: the cross workflow builds five small guest fixtures, including DS, but `scripts/ci/gbcross.sh` does not run them on macOS x86-64.
- Why: a Mach-O or x86-64 runtime problem can pass the compiler check.
- Where: `.github/workflows/cross.yaml` (`macos-x64`), `scripts/ci/gbcross.sh`, `runtime/tools/cross/gbcross.py`.
- Read first: the target entries and test inputs in `runtime/tools/cross/gbcross.py`; agree whether the run uses Intel hardware or Rosetta.
- Verify: run the fixtures on the chosen host, compare output with the native expectations, and report which of Intel and Rosetta was tested.

### Linux arm64: run native runtime tests (small)

- Missing: the CLI and launcher have Linux arm64 build targets, but the cross workflow has no Linux arm64 runtime run. Lifting an arm64 guest on another architecture does not test this host.
- Why: bugs in the arm64 host's fault handling, fibers or memory mappings can escape the normal tests.
- Where: `.github/workflows/runtime.yaml`, `scripts/ci/runtime-tests.sh`, and the runtime Makefile.
- Read first: the native runtime test job and `test-portable`.
- Verify: run the portable and applicable layer tests and one built fixture on a Linux arm64 runner.
- **Good first issue.**

### Android: the on-screen controller for more guests (medium)

- Missing: DS has a screen-switching controller and pen path, alongside layouts for Switch, Game Boy and GBA. N64 and the Master System family do not declare a touch layout in their run layers.
- Why: those programs need an external input device for controls on a touchscreen-only host.
- Where: `runtime/core/touchpad*.c`, `runtime/guests/{n64,sms}/run` and `docs/reference/input.md`.
- Read first: the existing layouts, including `runtime/guests/nds/run/touchpad.c`; propose the portrait and landscape layouts before coding.
- Verify: placement and touch tests plus device captures showing the controls and the program responding in both orientations.

### Variable refresh rate presentation: check real display timing (medium)

- Missing: Real display timing proof for variable refresh presentation. The runtime chooses an advertised present mode and the fixed-grid path can select FIFO for pacing. Timing fallback and mode selection tests do not check physical scanout.
- Why: changing the host cadence should avoid unnecessary repeats without changing guest timing or image output.
- Where: `runtime/core/present.c` (`pick_mode`, `display_period`), `runtime/gpuapi/vk/vk_swap.c`, `runtime/guests/switch/nvn`.
- Read first: the `video.present_mode` choices and the host feedback in `runtime/core/present.c`; guest-facing FIFO is not evidence of the host display mode.
- Verify: Measure flip intervals and dropped or doubled frames on fixed-refresh and variable-refresh hardware, with frame generation on and off. Check exported timing when supported and fallback on a driver without present feedback.

### Android and iOS: distribution packages, not just local builds (medium each)

- Missing: Android already makes a signed APK with a configured or debug key; iOS already makes a `.app` and can sign it with an identity and provisioning profile. The iOS packager does not export an `.ipa`; the cross build is not a release-distribution test for either host. Define which distribution formats and store metadata relift will support before adding them.
- Why: a successful build or debug install does not show that the package can be distributed and installed with release credentials.
- Where: `relift/src/{build,android,ios}.rs`, `runtime/host/{android_sdl3,ios_sdl3}.c`, `docs/guides/packaging.md`.
- Read first: `build_apk`, iOS `package` and `sign`, and how DS and Master System builds reach the common packager.
- Verify: package a synthetic input on each host; inspect the signed contents and required metadata, verify the signature, then install and launch through the agreed distribution path. Keep user keys out of test jobs.

### Android x86-64 and iOS simulator in CI (small each)

- Missing: CI matrix entries to build the existing Android x86-64 and iOS simulator targets, and run their fixtures where an appropriate emulator or simulator is available.
- Why: a host that accepts a target name should not silently drift into an unbuildable target.
- Where: `.github/workflows/cross.yaml`, `scripts/ci/gbcross.sh`, `runtime/tools/cross/gbcross.py`.
- Read first: the Android and iOS target tables and the release guard.
- Verify: Run the cross-build smoke for each existing target row and inspect the architecture. Where the runner can start the fixture, check its output against the native reference without requiring a physical mobile device.
- **Good first issue.**

### Cross builds for the Switch and Linux guests (medium each)

- Missing: the cross harness covers `gb`, `gba`, `n64`, `nds` and `sms`; it does not exercise Switch or Linux guest builds on Windows, Android or iOS. Its current input is a single program build and its runtime build, not a Linux shared-library graph.
- Why: compile breaks and packaging failures in these distinct link paths can go unnoticed.
- Where: `.github/workflows/cross.yaml`, `runtime/tools/cross/gbcross.py`, `relift/src/{build,layers}.rs`.
- Read first: the harness's `build.ninja` lookup and the target paths in `run_build`. Start with a synthetic program on an already supported target, not a promise to port every guest.
- Verify: a new job builds and checks the synthetic program and its linked layers on the chosen target; run it where the target supports execution and keep the release guard on.

### WebAssembly output: guests outside the current target list (large)

- Current: `wasm32-wasip1` accepts Game Boy, Game Boy Advance, Nintendo DS, Nintendo 64, Master System family and Genesis cartridge projects, static x86-64 Linux projects and `input.wasm`. Game Boy, Game Boy Advance, Nintendo DS and Nintendo 64 support mods in browser builds.
- Missing: runnable WebAssembly output for guests outside that list. Browser mod support is a separate feature from accepting the build target.
- Why: those inputs cannot be distributed for Wasmtime or the browser runner.
- Where: `relift/src/build.rs` (`run_build`), `relift/src/wasm_c.rs`, `runtime/host/wasm`, `.github/workflows/cross.yaml`.
- Read first: the linked C path and the existing fiber and frame-channel adapters. The Nintendo DS has two CPUs and two screens; do not assume it fits the Game Boy host.
- Verify: compile a synthetic fixture for one unsupported guest and compare its output or frame hashes with the native build. Cover unsupported host features with a clear error.

### Browser runner: integrated audio and input checks (medium)

- Missing: end-to-end coverage of sound and input in the standalone browser viewer. It already has audio, Gamepad input, prebuilt module loading and browser saves. Tests with browser API doubles, a mod file test in Chromium and the Nintendo DS save journey cover different paths.
- Why: a program can draw in the browser yet be silent, lack controller input or lose data when it is reopened. A successful command or worker build does not test those paths.
- Where: `runtime/host/wasm/index.html` (`run`, `stream`, worker `video` and `path_open`), `runtime/host/wasm/channel.c`, `scripts/ci/wasm-browser.mjs`, `launcher/web/tests/mod-file-browser.mjs`.
- Read first: the `V`, `A` and `K` channel messages and the cross-origin isolation check. Keep running an existing build separate from building or importing a project in the browser.
- Verify: start a packaged fixture in a supported browser. Check that a real user gesture enables audio, that keyboard and Gamepad input are sampled and released correctly, and that sound and input remain correct after a pause and resume.

### PS4 host for GameCube: pixel-engine feedback and a console build (medium)

- Missing: a GameCube host cross-links with OpenOrbis and opengnm, with its own picture, pad and audio path. Its GX renderer ignores pixel-engine feedback writes and returns zero on reads, so counters and bounding-box results are not implemented. The cross job stops at a synthetic ELF. There is no regular CLI route to package a lifted DOL for PS4 or repeatable console test of that package. The adapter runs GameCube code; it does not accept PS4 executables as guest inputs.
- Why: a program can draw correctly and still read the wrong values from the pixel engine. A linked ELF does not prove input, video, audio or readback on hardware.
- Where: `runtime/hosts/ps4/{gxgnm,ps4main}.c` (`ps4_gx_feedback`, `ps4_gx_pe_read`), `scripts/ci/ps4.sh`.
- Read first: the desktop GX renderer's feedback and bounding-box handling, then the PS4 adapter tests and `runtime/hosts/ps4/build.sh`.
- Verify: package a lifted synthetic DOL and run it on the console. Compare pixel-engine counters and bounding boxes, a known frame, pad input and audio with the desktop result. Keep the synthetic cross-link check.

### Browser hosts: a waking core may lose its CPU (check first)

- Current: on Linux, Android and Windows, when the process may run on enough whole cores, each emulated core's guest threads run on host CPUs of their own (`rl_place_guest_core` in `runtime/core/place.c`); on macOS and iOS the thread that holds an emulated core runs in the user-interactive QoS class. Both make it less likely that a guest thread loses its CPU to a thread of another core it just woke; neither is a guarantee: the host can still preempt it. A WASI build of the Linux guest runs on one host thread (`runtime/guests/linux/hostsched_wasi.c`); threads of the `.wasm` guest are pthreads, which a browser runs as Web Workers.
- Missing: the browser host has no explicit thread affinity or QoS control for guest threads. Where guest threads of several emulated cores run as Web Workers, the browser and the OS decide when each runs, and a waking thread can lose its CPU to the thread it woke for milliseconds.
- Why: on an unpinned, loaded Linux host, a guest thread was measured losing its CPU for milliseconds right after it woke another core's thread, and one Switch program's job queue then freed an item before the waker read it again. A host that lets that happen often turns a rare race in guest code into a frequent one.
- Where: `runtime/host/wasm`, `runtime/core/place.c`, `runtime/guests/switch/ksched.c`.
- Read first: the stall measure `a_wake_to_another_core_measures_the_wakers_host_stalls` in `runtime/guests/switch/tests/test_sched.c`, and how the scheduler wakes a core's host thread when it releases `hos.lock`.
- Verify: run that measure in a browser build of a multi-core guest under a stated CPU load and report the waker stalls (the count over 0.5 ms and the longest). Check correctness with a test that injects a delay into the waker right after the wake.

### Library mode: load tests, settings and resources (medium per target)

- Missing: Native client execution checks for the macOS dynamic library and Windows DLL, and an explicit contract for settings and resources when a library is loaded by another program. Linux ELF and WASI C emission are separate existing paths.
- Why: an input library has no main and must be built for the consumer's ABI, not launched or treated as an executable project.
- Where: `relift/src/library.rs` (`dispatch`), `relift/src/library/generate.rs`.
- Read first: `docs/start/03-first-library.md`, the Counter fixture under `guests/linux/guest/library` and its generated header.
- Verify: Build a fixture library, load it from a native client on each target and check its exported calls and resource lookup outside the build directory. Check that multiple clients or instances do not pick up one another's settings.

### Nintendo DS gameplay in the browser (medium, coordinate first)

- Missing: A sustained gameplay run from the production browser build, with bounded browser memory and no custom engine stack flags. The short DS browser fixture already checks frames and save reload; it does not establish gameplay timing or memory use for a large program.
- Why: A short fixture can miss deep guest calls and peak memory during startup or play.
- Where: `runtime/host/wasm/nds.c`, `runtime/guests/nds/run/`, `launcher/web/`.
- Read first: [Nintendo DS coverage](docs/reference/coverage.md) and [packaging](docs/guides/packaging.md).
- Verify: Drive a repeatable input sequence into gameplay with the normal browser settings. Compare frames and save data to the native run, and report frame times and peak browser process memory separately from load time. Add a redistributable regression fixture for any fixed stack or memory failure.


### Linux arm64: run the launcher natively (medium)

- Missing: A repeatable native arm64 smoke test of the graphical launcher and its AppImage on Linux. Cross-build and headless checks do not exercise the display, AppImage mount, or starting a built program on arm64.
- Why: A correct package architecture does not prove that a player can open or use it.
- Where: `.github/workflows/launcher.yaml`, `launcher/`, and `launcher/tests/`.
- Read first: [the launcher release guide](launcher/RELEASES.md).
- Verify: On an arm64 Linux host, launch the AppImage without an extraction override, build and open a synthetic project, then reopen it offline. Record package, display, and process results separately.


### Matched SDK inputs for portable builds (medium per target)

- Missing: Preflight and fixtures for matched target headers, libraries and SDK tools, especially Windows MSVC x64 and arm64 and user-supplied Apple SDKs. The managed Zig route covers SDK-free targets; it does not supply these SDKs, their libraries or signing tools.
- Why: A build can find a compiler and still select headers or libraries for the wrong target.
- Where: `relift/src/resources.rs`, `relift/src/apple/portable.rs`, `relift/src/cross.rs`, `launcher/`.
- Read first: [packaging](docs/guides/packaging.md).
- Verify: Cross-build a small fixture with each supported SDK and inspect its imports and target. Reject mismatched headers or libraries before linking. Run the result on the matching host. Use user-supplied SDKs where redistribution is not allowed.


### Desktop launcher package checks on native hosts (medium per host)

- Missing: Repeatable coverage for the desktop architectures and package paths not covered by existing native smoke tests. A headless start, Rosetta run or Wine run does not establish native graphical behavior or update rollback on the corresponding hardware.
- Why: A package can start under a compatibility layer without working on a fresh machine of the target architecture.
- Where: `launcher/tests/`, `.github/workflows/launcher.yaml`.
- Read first: [the launcher release guide](launcher/RELEASES.md).
- Verify: On the uncovered native hosts, install a test package, open the launcher, build and run a synthetic project, and check update and rollback separately. Record the OS, architecture, and exact package tested.


### Packaging and clean-host checks (medium per package)

- Missing: Repeatable package-level checks for the guest build formats that are not exercised end to end on a clean host. Testing a launcher AppImage or an unpackaged game binary is not a check of the guest AppImage.
- Why: A launcher can build and run a project locally while the distribution package omits data, runtime libraries or notices.
- Where: `relift/src/`, `launcher/tests/`, and `scripts/ci/`.
- Read first: [packaging](docs/guides/packaging.md) and [the licensing guide](docs/project/license.md).
- Verify: Package a synthetic project; start it on a clean supported host and check first frame, save reload, bundled data and license notices. Check failure when a required file is missing. Keep this separate from publishing real release assets.


## 4. Player features

### Player-selected multisample anti-aliasing on more renderers (medium)

- Current: GameCube has a renderer path for player-selected MSAA. The menu checks the renderer's supported sample counts. Window post filters such as FXAA, SMAA 1x and CMAA2 are a separate path. So are guest-requested NVN multisample targets.
- Missing: extend player-selected MSAA to additional renderers only where it can change the actual sample count without changing guest-visible results.
- Why: MSAA needs to happen while drawing the scene, not on the finished picture. A selectable option should match an actual renderer capability.
- Where: `runtime/core/post_caps.c`, `runtime/core/menu.c` and the selected guest renderer; see `runtime/guests/gc/tests/test_gxvk.c` for player-selected MSAA and `runtime/guests/switch/vk/tests/test_nvn_msaa.c` for guest-requested MSAA.
- Verify: measure the actual sample count and resolve on supporting hardware, compare shown pixels with the option on and off, and test the unsupported-choice response.

### Upscalers: real host coverage (medium, coordinate first)

- Current: the window stage has spatial filters including FSR 1, NIS and SGSR 1. The in-frame path can use TAA, SMAA T2x, SGSR 2, Arm ASR, FSR 2, FSR 3.1 and vendor libraries for DLSS, FSR 4 and XeSS when the device and scene inputs allow it. MetalFX Spatial and Temporal have a backend and availability checks. Translated guest DLSS is a separate path.
- Missing: for each vendor backend, record a run on supported hardware that confirms which method ran and which result it produced. A fallback image does not establish that the requested method worked.
- Why: a fallback picture can hide an unavailable or incorrectly selected backend.
- Where: `runtime/core/upscale.c`, `runtime/core/vendorup.c`, `runtime/core/sceneup.c`, `runtime/guests/switch/nvn/nvn_dlss.c`.
- Read first: the existing scene inputs and fallback rules. A temporal backend needs valid depth, motion and jitter, not just the finished picture.
- Verify: use `runtime/core/tests/test_upscale.c`, `runtime/core/tests/test_upscale_images.c` and `runtime/core/tests/test_vendorup.c`; on supported and unsupported hosts check the reported active method, then run a sequence through resize and history reset. Check that an unfiltered option stays unchanged.

### Save states (large)

- Missing: no player command saves and restores a whole running machine. Cartridge saves store persistent data, the diagnostic snapshot collects files and logs, and device helpers such as the Master System PSG save and restore only their own state. The Game Boy checker uses its oracle's state format, not a runtime save format.
- Why: resume a session at the same point and make tests easier to repeat.
- Where: `runtime/core/sched.c`, `runtime/core/snapshot.c`, `runtime/guests/sms/psg.c`, `check/src/gb/machine.rs` and the first guest's run loop and devices.
- Read first: agree on a format and a safe boundary in the issue. Start with one hardware guest. Store guest memory, CPU and device state and pending events; do not dump host stacks, pointers or graphics handles. Decide how saves, audio buffers and older or incompatible state files are handled.
- Verify: at the agreed boundary save and restore in a fresh process. Compare memory, frames and audio with an uninterrupted run of the same input. Reject a mismatched program or a damaged state without changing the running machine or its saves.

### Mouse and stick capture in input settings (small to medium)

- Missing: the SDL3 settings already capture keys, pad buttons and triggers and save the new binding. The binding model also accepts mouse controls and stick axes, but the capture handler does not offer mouse buttons, mouse look or the full stick axes. They still need manual bindings where the guest exposes them.
- Why: Players should not need to edit a file to bind a control the input model already accepts.
- Where: `runtime/host/window_sdl3.c` (`bind_event`), `runtime/core/menu.c`, `runtime/core/ports.c`, `core/input/src/native.rs`.
- Read first: [Input ports and bindings](docs/reference/input.md). Agree how to tell a deliberate movement from stick drift or the pointer moving to a menu control.
- Verify: extend the menu input tests; use a synthetic program to check capture, cancel, persistence after restart, and that the captured event does not also reach the guest.

### Library projects in the native launcher (medium, coordinate first)

- State: the native launcher has a library, per-project settings, component downloads and a build queue. It reads build metadata without running the input.
- Missing: Target, output and resource choices for library projects in the native launcher. The launcher already queues a library build, but uses one fixed build target. The CLI supports native Linux ELF, macOS arm64 dynamic libraries and Windows x64 DLLs, and can emit C for Linux AArch64 library inputs targeting WASI.
- Why: The consumer's ABI, not the current launcher host, decides which library product is useful.
- Where: `launcher/src/ui/source_view/`, `launcher/src/addons.rs`, `launcher/src/backend.rs`.
- Read first: [Use an arm64 library from a host C application](docs/start/03-first-library.md), which states the current CLI and launcher limits.
- Verify: Open a synthetic library project in the launcher, select an available target and build it. Check that target-specific output choices match the CLI, that unsupported choices have a reason, and that the resulting client uses the selected resources.

---

### Settings that save without taking effect (medium, one group at a time)

- Missing: Some settings can be saved in the launcher or pause menu without a corresponding effect on the selected guest or renderer. Both interfaces should offer only applicable player choices; correctness workarounds should remain debug overrides.
- Why: Persisted settings are not useful if they leave the game unchanged or imply a capability the host lacks.
- Where: `relift/src/game_settings.rs`, `runtime/core/settings.c`, `runtime/core/menu.c`, and the affected guest renderer.
- Read first: [configuration](docs/reference/configuration.md) and [debug settings](docs/reference/debug-settings.md).
- Verify: For each changed group, check both interfaces with supported and unsupported configurations. Change and reload each offered value, assert the actual effect or documented restart, and check that debug overrides still parse without appearing in either player interface.


### A project-defined pause menu (medium, coordinate first)

- Missing: A project can change the existing menu's style, labels and assets. It cannot supply a replacement layout with working controls wired to the same settings, input and resume actions.
- Why: A project can match the game's presentation without reimplementing settings persistence or leaving the player stuck in a menu.
- Where: `relift/src/menu_theme.rs`, `runtime/core/menu.c`, `runtime/core/menu_draw.c`, and `runtime/host/menu_rmlui.cpp`.
- Read first: [configuration](docs/reference/configuration.md) and [input](docs/reference/input.md).
- Verify: Use a synthetic project with a different layout and a working setting. Open, navigate, change the setting and resume with keyboard and controller. Check the shipped menu still works with no replacement and when a replacement cannot load.


### Pause menu shortcuts shown to the player (small)

- Current: the menu uses the active controller shortcut and supports a disabled controller binding; `menu_names_the_current_controller_shortcuts_in_plain_words` covers these cases.
- Missing: cover the full shortcut hints and their actions end to end for the standard and project-themed menu, including configured keyboard shortcuts and a disabled controller shortcut.
- Why: a displayed shortcut should work when another program takes the controller's Guide button, and a disabled shortcut should not be offered as a fallback.
- Where: `runtime/core/menu.c`, `runtime/core/menu_draw.c`, `runtime/core/menu_wire.c`.
- Read first: [input](docs/reference/input.md).
- Verify: show the hints with default, custom and disabled bindings, then open the menu using the shown keys or buttons. Check both the standard and project-themed menu.


## 5. Tooling, CI and docs

### Test-ROM coverage per guest

#### Game Boy corpus growth (small)

- Missing: CI runs 42 selected cases from public suites, not the complete suites. Add coverage for behavior those cases miss.
- Why: A regression outside the selected cases can pass all current shards.
- Where: `runtime/guests/gb/devtests/ci_cases.toml`, `runtime/guests/gb/devtests/ci_corpus.py`, `scripts/ci/gb-corpus.sh`.
- Read first: The selected case manifest and each suite's license and expected result format.
- Verify: add one licensed case that checks behavior the subset misses. Check it fails on a wrong answer and the affected split passes on a cold runner under 15 minutes.
- **Good first issue.**

#### GBA public suites in CI (medium)

- Missing: there are synthetic GBA end-to-end cases, including the web smoke fixture, and a NanoBoyAdvance oracle harness. There is no CI corpus of fetched public GBA suites run through relift.
- Why: Public suites can exercise timing and device cases not covered by synthetic smoke tests.
- Where: `relift/tests/e2e_gba.rs`, `check/oracle/nba/`, `scripts/ci/gb-corpus.sh` as a model.
- Read first: check each suite's license and pin fetched files by hash.
- Verify: define a pass and fail signal for each ROM, including timeout and wrong output. Check the job catches a failure.

#### N64 public suites in CI (medium)

- Missing: A CI job for suitably licensed public Nintendo 64 test ROMs. The synthetic fixture compares a frame to a recorded ares hash, and some public RSP answers are tested without running the ROM itself.
- Why: Tests built from individual expected answers do not exercise the public suite as a whole program.
- Where: `relift/tests/e2e_n64.rs`, `check/oracle/ares/`, `scripts/ci/tests-relift-e2e.sh`.
- Read first: The suite inventory and pinned reference answers in `docs/coverage/n64/`.
- Verify: Pin the chosen test ROMs and expected hashes and run the relift builds to the same fixed frame in CI.

#### Nintendo DS public suites in CI (medium)

- Missing: CI runs the repository's timing and main RAM arbitration ROM builds. It does not run a broader fetched public DS suite.
- Why: A fetched suite can exercise combinations of CPU and device behavior beyond the local timing fixtures.
- Where: `scripts/ci/nds-timing-sdk.sh`, `relift/tests/e2e_nds_timing.rs`, `.github/workflows/ci.yaml`.
- Read first: The suite inventory in `docs/coverage/nds/` and the existing pass signals.
- Verify: run one suitably licensed, hash-pinned suite with a stable pass signal. Do not add it to a job that already needs most of its time limit.

#### Master System family public ROMs (small)

- Missing: `z80-sst` and `z80-zexdoc` test the CPU; synthetic Master System and SG-1000 cartridges test parts of the machine. There is no job for a public VDP or Master System ROM suite.
- Why: Correct Z80 results alone do not establish console video or device behavior.
- Where: `scripts/ci/`, `relift/tests/e2e_sms.rs`, `relift/tests/e2e_sg.rs`.
- Read first: The Master System family suite inventory in `docs/coverage/sms/`.
- Verify: one licensed, hash-pinned ROM with a known memory, frame or audio result; show a wrong answer fails.

### CI jobs

#### Enforce the 15-minute job limit (small)

- Missing: A repository-wide check for explicit job timeouts at or below 15 minutes. The release-workflow check covers only its named workflows and does not identify the existing long LLVM build exception by exact job.
- Why: An unbounded or oversized job can miss the project CI budget without failing a check.
- Where: `scripts/ci/workflows.sh`, `scripts/ci/workflow-pins-test.sh`, `.github/workflows/llvm-wasm.yaml`.
- Read first: `scripts/ci/release-workflows-test.sh` and the documented LLVM build exception.
- Verify: Make the check fail for an absent timeout and an over-limit timeout in a fixture workflow, and allow only the named browser LLVM `build` job while that exception remains. Measure cold jobs separately; passing a timeout check does not prove a job finishes within it.
- **Good first issue.**

#### Compile the SDL3 audio host for Windows and Android (small)

- Missing: the Linux and macOS runtime jobs syntax-check `runtime/host/audio_sdl3.c` and the libopus host shim. The Android host guard checks only the Android window and display sources; it does not cover the audio source. The regular cross matrix does not check this backend for Windows or Android.
- Why: Host-specific declarations and compiler flags can break audio even when the common tests pass.
- Where: `runtime/Makefile` (`host-check`), `scripts/ci/runtime-tests.sh`, `scripts/ci/android-host-check.sh`, `.github/workflows/cross.yaml`.
- Read first: The native `host-check` rule and the target header setup in the cross harness.
- Verify: syntax-check with the target's headers and flags; a planted target-specific error must fail the job.
- **Good first issue.**

#### ShellCheck over `scripts/ci` (small)

- Missing: the workflow check calls actionlint with `-shellcheck=` and does not run ShellCheck over `scripts/ci/*.sh`.
- Why: Workflow validation does not catch standalone shell quoting mistakes.
- Where: `scripts/ci/workflows.sh`, `.github/workflows/ci.yaml`.
- Read first: pin ShellCheck by version and SHA-256 in `scripts/ci/lib.sh`, as for the other tools. Fix what it finds rather than hiding the warnings.
- Verify: the check passes and fails on a planted quoting error.
- **Good first issue.**

#### Check license notices in the final packages (medium, coordinate first)

- Missing: Byte checks for the full notice inventory in the built packages. The launcher AppImage already extracts and checks its runtime notice, but that is not coverage of all the AppImage notices or of the other package formats.
- Why: Staging the notice is not enough if the exported package drops or changes it.
- Where: `scripts/ci/workflows.sh`, `scripts/ci/test_launcher_notices.py`, `launcher/android/package.sh`, `launcher/appimage.sh`, `.github/workflows/launcher.yaml`.
- Read first: The scoped manifest and [the licensing guide](docs/project/license.md).
- Verify: Inspect the unpacked output of each covered package job and compare each notice against the expected inventory. Use a fixture with a missing or changed notice to check the failure path.

### Commands

#### `relift check` and `relift where` (small to medium)

- Missing: both parse and stop with "not implemented yet". `relift-check` is a separate checker; keep its dependencies out of the release CLI. `where` could join the addresses and symbols already used by reports and analysis.
- Why: These commands currently advertise entry points that cannot check an input or resolve an address.
- Where: `relift/src/cli.rs`, `relift/src/main.rs`, `relift/src/report.rs`, `check/README.md`.
- Read first: The CLI command definitions and the module and symbol data already used by reports.
- Verify: add CLI cases for a known address, no match and a module-relative address. For `check`, state the checker and fixture used and test that a mismatch gives a failing exit status.

#### `relift coverage` and `relift diff` beyond Switch (medium)

- Missing: `coverage` builds its rows from the Switch project loader and `diff` uses the Switch live-run harness. Other guests have their own discovery tools. Start by exposing one more guest through `coverage`; live comparison is a separate step.
- Why: Contributors need the same discovery diagnostics and comparison tools for other guests.
- Where: `relift/src/coverage.rs`, `relift/src/switch/diff.rs`, the guest's `tools` and discovery code.
- Read first: The existing Switch coverage rows and the next guest's discovery output; start with a common field that can be checked.
- Verify: use a synthetic input with known entries and one unresolved transfer. Check module-relative addresses and JSON output; for `diff`, catch a deliberate mismatch.

### Documentation

#### Generate the native input port table (small)

- Missing: the input reference's hand-written table omits Nintendo 64 and the Master System family, which already have declarations in code.
- Why: A hand-written table can drift as guests add ports.
- Where: `docs/reference/input.md`, `core/input/src/native.rs`, `.docgen.yaml`, `scripts/ci/docs.sh`.
- Read first: The source declarations and the existing docgen markers in the input reference.
- Verify: have docgen read the declarations and generate the table. Change a fixture or declaration and show `check -diff` catches the stale table. Run `scripts/ci/all.sh docs`; do not edit generated marker bodies.
- **Good first issue.**

#### Missing pages and stale statements (small each; good first issues)

- Missing: An individual Nintendo DS guest page on the docs site, appropriate Z80 and RSP links, and the missing VR4300 checker table row. Some N64 RDP and audio, ARMv5TE, Vulkan build and console import statements also lag behind the code.
- Why: A missing page or an outdated claim can send a contributor to the wrong code.
- Stale statements to fix: the Nintendo 64 README says RDP and audio are absent; the ARM32 README says no guest uses ARMv5TE; the Vulkan forwarding README says a Switch build does not compile it or the host code; the first-console-import guide lists Switch and the two Game Boy families as if those are the only console inputs.
- Where: `guests/nds/`, `guests/n64/README.md`, `cpus/arm32/README.md`, `runtime/gpuapi/vk/README.md`, `docs/start/03-first-game.md`, `docs/nav.md`, `check/README.md`, `launcher/RELEASES.md`.
- Read first: The docs navigation and the current guest, checker and runtime entry points.
- Verify: Confirm each corrected statement against the relevant source or a fixture. Run the generated-docs check and build the site; open all changed pages and check their links.

---

### A matched native profiling toolchain (medium)

- Missing: Managed selection can locate a matching profile reader, but it does not provide a complete native Clang, instrumentation runtime and `llvm-profdata` set for each desktop host. The browser compiler is a separate component.
- Why: A user should be able to generate, merge and use profiles without guessing which LLVM versions work together.
- Where: `relift/src/pgo.rs`, `launcher/src/components/`, `scripts/ci/native-tool-pins.json`.
- Read first: [configuration](docs/reference/configuration.md) and [the launcher release guide](launcher/RELEASES.md).
- Verify: In a clean host environment, generate a profile with the selected compiler and runtime, merge it with the matching reader and use it in a second build. Check required shared libraries and reject an incompatible profile tool.


### Android build tools from official SDK downloads (medium)

- Missing: The offline archive verifier does not install an Android SDK or JDK. A launcher-managed setup needs exact host-specific pins, explicit acceptance of the matching SDK terms and a checked install from the official source.
- Why: The offline pin list cannot tell whether a player has accepted those terms or whether the installed SDK is complete.
- Where: `scripts/ci/android_toolchain_pins.py`, `launcher/src/components/`, and `relift/src/android.rs`.
- Read first: [packaging](docs/guides/packaging.md) and `scripts/ci/android_toolchain_pins.md`.
- Verify: Reject a declined or outdated consent, a changed archive and an incomplete staging tree. On each enabled host, build and verify a synthetic APK using the selected SDK, NDK and JDK. Do not mirror SDK packages without redistribution rights.


### Prebuilt Rust runtime link inputs (medium per target, coordinate first)

- Missing: Cover the build targets and feature combinations that still compile Rust link inputs from source. Treat managed Rust archives, native C runtime kits and standalone library output as separate products.
- Why: Installing an ordinary C build toolchain should be enough for a managed build with matching prebuilt inputs.
- Where: `relift/src/xlate.rs`, `relift/src/runtime_link.rs`, `launcher/src/components/`, and `.github/workflows/release-runtime.yaml`.
- Read first: [packaging](docs/guides/packaging.md) and [the launcher release guide](launcher/RELEASES.md).
- Verify: Build a synthetic project on a clean path without Cargo using the exact target and feature set. Refuse an archive for a different target or release. Check browser and native archives separately.


## 6. New guests

This section is for systems with no guest implementation. Open work on systems with code belongs under [Guests](#1-guests) or [CPU and GPU translators](#2-cpu-and-gpu-translators). Propose a plan in an issue before writing code: a new guest takes several PRs.

The Game Boy guest is a model for a small hardware-register guest. See `cpus/sm83` for the decoder, Sail model and generated lift, `guests/gb/` for formats, discovery and tools, and `runtime/guests/gb/` for the machine. Start with one documented input format, one public or synthetic test program and a way to compare its results. A new guest needs a README, the workspace and runtime charter checks, and zero interpreted guest instructions at run time. If no suitable Sail model exists, see `cpus/sm83/sail/sm83.sail` and `core/sail` for how to write one.

#### Game Boy DIV-APU edge timing (`apu.frame`)

- Open hardware measurement: sample NR52 at each reachable CPU M-cycle offset after writing `$FF04` with DIV bit 5 high in native color double speed. Repeat from a phase-matched natural falling edge; capture sweep overflow and length expiry independently on CGB0, CGB-B, CGB-E and AGB. Relift's cycle-offset regression is a software baseline, not a hardware oracle. [Pan Docs](https://github.com/gbdev/pandocs/blob/ceaa9d2e0a3cc8e2f85bba2724bfa5382e2bc92b/src/Audio_details.md#div-apu) gives the selected DIV bit and clock divisors. SameSuite's [natural sweep timing](https://github.com/LIJI32/SameSuite/blob/40f608914f965116e7b6f37637b56572e3b28004/apu/channel_1/channel_1_sweep.asm) and [software DIV length clocking](https://github.com/LIJI32/SameSuite/blob/40f608914f965116e7b6f37637b56572e3b28004/apu/div_write_trigger.asm) do not establish the corresponding double-speed NR52 offsets.

#### Game Boy wave-RAM and noise retrigger timing (`apu.ch3`, `0xFF23`)

- `apu.ch3`: the lifted six-model fixture tests all 16 CPU read and write addresses at two settled positions. Matching physical results are still needed for DMG's one-fetch access aperture and its exact CH3 retrigger collision phases: capture the resulting 16 bytes to distinguish unchanged RAM, a byte-zero replacement and aligned four-byte copying. Check AGB active read and write independently rather than inferring them from retrigger noncorruption. [SameSuite](https://github.com/LIJI32/SameSuite/blob/f71b4b3c3773b771f94955f5081dd2b36aabe54d/apu/channel_3/channel_3_wave_ram_locked_write.asm) varies playback timing at one CPU address on CGB; [Blargg](https://github.com/retrio/gb-test-roms/blob/c240dd7d700e5c0b00a7bbba52b53e4ee67b5f15/dmg_sound/source/10-wave%20trigger%20while%20on.s) checksums 16 resulting bytes for selected phases rather than naming each byte and collision offset.
- `0xFF23`: sweep the second NR44 trigger before, on and after the DIV-APU falling edge on identified DMG revisions, with a single-trigger control. Measure noise restart timing as well as NR52 lifetime so a length-counter effect cannot stand in for an LFSR restart. [SameSuite's fast repeat](https://github.com/LIJI32/SameSuite/blob/f71b4b3c3773b771f94955f5081dd2b36aabe54d/apu/channel_4/channel_4_lfsr_restart_fast.asm) uses CGB PCM34 and does not align to DIV. Its [extra-length test](https://github.com/LIJI32/SameSuite/blob/f71b4b3c3773b771f94955f5081dd2b36aabe54d/apu/channel_4/channel_4_extra_length_clocking-cgb0B.asm) writes with trigger clear after the first trigger.
