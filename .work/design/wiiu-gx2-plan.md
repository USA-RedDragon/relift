# Wii U GX2 first program: plan (lane wiiu-r15, 2026-12-07)

Target: wut's GX2 clear + triangle sample, headless, one frame compared with Cemu's frame at the same frame number.

## State found
- No Wii U GPU path exists: no `gpus/r700`, no `runtime/guests/wiiu/gx2*`, no wut GX2 sample source or RPX on this PC
  (`/opt/devkitpro/examples/wiiu` is absent; only wut headers and libwut.a). The fixture must be written by us
  (C against `gx2/*.h`, built by the fixtures' `build.sh`, GFD shaders from a free assembler or hand-encoded R700 words).
- The runtime has the pieces to reuse: the Vulkan presenter, 60 Hz vsync timeline and headless frame dump from the Switch
  (`runtime/guests/switch/nvn`, 56,690 lines in all, of which the reusable core is the presenter and pipeline cache).
- So the first frame cannot be stood up in this lane; below is the plan, in order, with sizes.

## Surface (wut headers, counted)
- 198 distinct `GX2*` functions in `gx2/*.h`. The sample needs about 45: Init/Shutdown, GetSystemTVScanMode, CalcTVSize,
  SetupContextStateEx/SetContextState/SetDefaultState, InitColorBufferRegs, SetColorBuffer, SetTVBuffer, SetTVEnable,
  ClearColor, SetFetchShader/InitFetchShaderEx, SetVertexShader/SetPixelShader, SetAttribBuffer, DrawEx,
  CopyColorBufferToScanBuffer, SwapScanBuffers, Flush, WaitForVsync, SetSwapInterval, DrawDone, GetSwapStatus, SetViewport,
  SetScissor, SetBlendControl/ColorControl/DepthStencil, SetRasterizerClipControl, Invalidate.
- Plus coreinit it imports: MEMAllocFromDefaultHeapEx/MEMAllocFromFrmHeap (present/new: FrmHeap and MEM1 heap), OSScreen not used.
- Bind them in `runtime/guests/wiiu/gx2.c` as the host functions of `gx2.rpl`, same table scheme as coreinit.c/threads.c;
  the coverage test then reads three tables. Est. 1,500 lines C for the sample's set, 6,000 for the whole 198.

## 1. GX2 command layer (not PM4)
- Per design note: do not emulate the PM4 stream. Each GX2 call mutates a `gx2_state` (colour buffer, viewport, scissor,
  blend, shaders, attribs, uniforms, fetch shader) and Draw/Clear/Copy append a record to a host command list; Flush/Swap
  submit it. Context state objects (GX2ContextState, 0x9800 bytes in wut) are guest memory the title owns: GX2SetContextState
  copies the saved register shadow, so keep the guest struct as a Latte register image.
- **Latte register set**: the registers GX2 writes are the R7xx context (0xA000-0xA3FF, ~1,000 words), config
  (0x8000..) and SQ resource/sampler (0xE000, 0xF000 .. loops/consts) ranges; GX2 itself uses ~330 of the context ones for a
  triangle (CB_COLOR0_*, PA_SC_*, PA_CL_VPORT_*, SPI_*, SQ_PGM_*, VGT_*, CB_BLEND*, DB_*). Keep a 16,384-word shadow
  array; each GX2 setter writes its registers by name using `gx2/registers.h` (636 lines of wut's register structs), draws
  read the shadow. This is the interface the shader translator and pipeline key use; no PM4 parser is needed unless a title
  issues raw PM4 (GX2 display lists: `GX2BeginDisplayList` record by replaying the same calls).
- Sizes: shadow struct and setters 800 lines; draw/clear/copy records 400; flush/swap/timestamp/vsync events 300.

## 2. Shader translation: R600/R700 ISA to SPIR-V (`gpus/r700`)
- Spec: AMD's public R600 Family Instruction Set Architecture (and R700 Family ISA) documents; no emulator source.
- Input: a GFD blob's `GX2VertexShader`/`GX2PixelShader` microcode (64-bit CF words, ALU clauses of 64-bit slots in groups of
  up to 5 (x,y,z,w,t), TEX/VTX fetch clauses of 128-bit words, EXPORT words to POS/PARAM/PIX).
- Pieces and sizes (Rust crate, same layering as `cpus/*`: a table from the ISA, decode, translate):
  - decoder for CF (≈60 opcodes used: ALU, ALU_PUSH_BEFORE, TEX, VTX, JUMP/ELSE/POP, LOOP_*, CALL, EXPORT(_DONE), END_OF_PROGRAM,
    MEM_*), ALU (≈200 ops: op2 ADD/MUL/MULADD/DOT4/MAX/MIN/SETcc/CNDcc/FLT_TO_INT/RECIP_*/SQRT/EXP/LOG/SIN/COS, with
    OMOD/clamp/abs/neg modifiers, predicate, literal and constant-file/kcache sources) and fetch words: ~2,500 lines;
  - clause scheduler to SSA (VLIW5 groups read-before-write semantics, PV/PS previous-vector/scalar registers, indexed GPRs,
    AR loop register): ~2,000;
  - SPIR-V emission with exactness defaults: denormals flushed, `RECIP_IEEE` vs `RECIP_FF`, `MULADD` vs `MULADD_IEEE`
    (0*inf rule), clamp bit; per-game native-math knob later (design note, UI needs approved mockup): ~2,500;
  - fetch shader (vertex-fetch program) folded into the vertex stage's input layout: ~500;
  - tests: decode against the AMD documents' encoding tables (a table crate generated from them, like the Sail templates)
    and a reference interpreter on small programs: ~1,500.
- Triangle needs ~12 ALU ops, 1 export per stage; exercises position export, one param, colour export, no loops.

## 3. Resources and formats
- Surfaces: GX2Surface, tile modes (linear, 1D, 2D macro tiled): the triangle sample uses the TV colour buffer
  (1280x720 R8G8B8A8, 2D tiled) which is only written by the GPU and resolved, so detiling happens only at the copy to the
  scan buffer: AMD address library (micro/macro tile, bank/pipe swizzle) ~800 lines for the colour 2D tiled mode;
  other modes and depth 2,000 more for real titles.
- Vertex buffers: guest memory as big-endian words with endian swap by `GX2_ENDIAN_SWAP` mode in the buffer resource.

## 4. The frame and the Cemu comparison
- Headless: run the lifted program, hold on SwapScanBuffers N (the frame number the sample draws in), dump the TV scan buffer
  (render target after resolve, detiled) as PNG; the same Vulkan path as `runtime/guests/switch` frame capture.
- Cemu: `check/oracle/wiiu/cemu-run.sh` with a frame capture at swap N (Cemu 2.6 has a built-in screenshot hotkey; use its
  graphic-pack-free dump or compare against the screenshot at the same swap number counted by `GX2SwapScanBuffers` log) and
  a pixel diff in `compare.sh` (exact match required for a flat clear + flat/gradient triangle; edges follow the R7xx
  rasterizer's top-left rule; first diff tolerated to the sub-pixel only if proven by the rule, never a threshold).
- The sample also draws a clear colour (GX2ClearColor) first: that frame can be compared before any shader exists, so the
  steps below are order of work.

## Order, each a checkable result
1. gx2.c binds GX2Init/…/SwapScanBuffers; sample writes a log; clear-only frame dumped and byte-equal to Cemu's. (1 lane day)
2. Register shadow + context state; log of register writes of the sample equals Cemu's PM4 capture of the same calls. (1)
3. R700 decode with AMD tables; the sample's two GFD shaders disassemble and match the docs by hand. (1-2)
4. Translate, Vulkan pipeline, triangle drawn, compared with Cemu's frame. (2)

## Step 1 landed (lane wiiu2, 2026-12-07)
- `runtime/guests/wiiu/gx2.c` binds the 48 GX2/GX2R imports of wut's gx2_triangle and gx2_gyro_cube samples (the two
  import lists are the same plus GX2SetVertexUniformReg, GX2SetDepthOnlyControl, GX2DrawIndexedImmediateEx). Each
  setter writes its Latte registers by byte offset (`gx2.h`) into a 64Ki-word shadow, and into the current
  GX2ContextState's GX2ShadowState at the place the command processor's LOAD_*_REG ranges give it; GX2SetContextState
  loads them back. Clears, the scan-buffer copy, draws and swaps are records run at GX2Flush/DrawDone/Swap.
- The GPU side is headless and on the CPU: colour (RGBA8) and depth (FLOAT_R32) clears and the copy to the scan
  buffer write guest memory in the surfaces' tiled layout; `RELIFT_WIIU_DUMP=DIR` writes the shown TV/DRC scan
  buffers as PNG per flip. Draws keep the 0x28000 context page and are counted, not rasterized (step 3/4).
- `surface.c`: AMD's R600 address library rules (MIT) for the Wii U's one configuration (GB_TILING_CONFIG 0x44902,
  R7xx): sizes, alignment, tile-mode degrades, mip offsets, macro/micro-tiled addresses. Checked against Cemu on 16
  surfaces (`tests/fixture/surfaces.c`: 2D/1D/array/cube/3D/MSAA4, BC1/BC3, RGBA16F, R8, linear) plus TV/DRC sizes.
- `sysmods.c`: proc_ui (foreground until `RELIFT_WIIU_FRAMES` flips), nn_ac + nsysnet (no network), vpad (a still
  GamePad), FSA reads of `/vol/content` from `RELIFT_WIIU_CONTENT`. coreinit gained frame heaps, MEMCreateExpHeapEx,
  MEMGetBaseHeapHandle, OSGetTitleID (a plain app id, so WHB takes the ProcUI path), a 40 MiB foreground bucket.
- Frame check: `tests/fixture/clear.c` (720p, blue clear) gives a TV frame byte-equal to Cemu's own F12 capture of
  the TV texture (`check/oracle/wiiu/cemu-frame.sh`), test `the_gx2_clear_frame_is_cemus`. gx2_triangle.rpx runs
  headless at 1920x1080 (Cemu's scan mode); its frame matches Cemu everywhere outside the triangle.
- Needed on the way: the analysis now tracks the stack pointer at the CPU's address width (`Frontend::address_bits`,
  32 on the Espresso), and the wiiu Module carries .rodata, so newlib's printf jump table (a relative table whose
  base is spilled to the frame) resolves.

Left for steps 2-4: PM4-free register log compared with Cemu's (Cemu's log has no register dump; a PM4 capture or
decaf's pm4 capture is the oracle), the R700 decoder/translator (`gpus/r700`), fetch shader program words (the
streams are kept; GX2InitFetchShaderEx writes zero words), Vulkan presentation, GX2CalcTVSize of 480p (the oracles
disagree), DRC scaling, MSAA and other clear formats (they stop with the name).
