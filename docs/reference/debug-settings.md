# Debugging settings

The runtime's debugging aids are set with environment variables (and, for
those that are also settings, with `--relift-set key=value` or
`settings.json`; see [Settings](configuration.md) and
[Using relift](../guides/usage.md)). This page lists them. Every entry comes from
code: the settings table of the core, the table of environment variables in
[the C runtime](../../runtime/README.md), and the source files, for variables
that read the environment and have no row in that table. A
variable with a doc comment shows the first line of it; read the rest at the
file named. A debugging aid is built into dev builds; the GDB server and the
snapshot are never in a player package.

The guides that use these: [Debug a game with gdb](../guides/debug-gdb.md),
[Capture a frame with RenderDoc](../guides/debug-renderdoc.md) and
[Take a snapshot of a running game](../guides/debug-snapshot.md).

## Core settings

The settings the core declares for debugging. Each entry has the key, the label,
the environment variable, the type and range, and the description, as the
source declares them.

<!-- docgen:code file=runtime/core/settings.c region=debug-settings -->
```c
{
    .key = "renderdoc.capture",
    .type = RL_SETTING_STRING,
    .label = "RenderDoc capture",
    .description = "<present>[:<frames>]: when the program runs under RenderDoc, capture that many frames "
                   "(default 1) from the numbered guest present (counting from 1), including runs with no "
                   "window. file: capture the next present each time a file named capture-next appears in "
                   "the capture folder (the program removes it). Only Vulkan work is captured. Empty: off",
    .env = "RELIFT_RENDERDOC_CAPTURE",
    .audience = RL_AUDIENCE_DEBUG,
},
{
    .key = "renderdoc.capture_dir",
    .type = RL_SETTING_STRING,
    .label = "RenderDoc capture folder",
    .description = "Where RenderDoc writes the captures renderdoc.capture asks for. Empty: the captures folder of "
                   "the user data folder",
    .env = "RELIFT_RENDERDOC_DIR",
    .audience = RL_AUDIENCE_DEBUG,
},
{
    .key = "present.capture",
    .type = RL_SETTING_STRING,
    .label = "Window capture (debugging)",
    .description = "Debugging: <folder>[:<every>][:<from>-<to>] writes the window's pictures exactly as they reach "
                   "the screen, after relift's scaling, picture passes and overlays, as "
                   "<folder>/present-<frame>-d<draw>.png (frame: the number of the guest frame handed to the "
                   "window; draw: the number of the swapchain image drawn, counting from 1), every <every>th draw "
                   "(default 1), only draws of the frames from <from> to before <to> when given, with a log line "
                   "each saying what the presenter drew. Each capture waits for the GPU. Empty: off",
    .env = "RELIFT_PRESENT_CAPTURE",
    .audience = RL_AUDIENCE_DEBUG,
},
{
    .key = "present.flash",
    .type = RL_SETTING_STRING,
    .label = "Flash watch (debugging)",
    .description = "Debugging: <folder>[:<threshold>] reads back every new frame the window shows and, when one "
                   "frame differs sharply from the frames on both sides while those two agree, writes the three as "
                   "<folder>/flash-<frame>/present-<n>.png with flash.json (threshold in luminance steps, default "
                   "10). Each new frame waits for the GPU. Empty: off",
    .env = "RELIFT_PRESENT_FLASH",
    .audience = RL_AUDIENCE_DEBUG,
},
{
    .key = "debug.gdb",
    .type = RL_SETTING_INT,
    .label = "GDB server port",
    .description = "A port on 127.0.0.1 where a GDB remote-protocol server waits for gdb or lldb, which then see "
                   "the guest's threads, registers and memory by guest address. 0: off",
    .env = "RELIFT_DEBUG_GDB",
    .def_int = 0,
    .min_int = 0,
    .max_int = 65535,
    .audience = RL_AUDIENCE_DEBUG,
},
{
    .key = "debug.trace_fn",
    .type = RL_SETTING_STRING,
    .label = "Trace function calls (debugging)",
    .description = "Debugging, in a development build: comma separated globs of the lifted functions whose entry is "
                   "logged (`trace` lines with the function and the first three argument registers, then the "
                   "return addresses of its caller and the caller's caller where the CPU keeps a frame chain). A "
                   "glob is tried against the host symbol, the guest name, module+0x<offset> and fn_<8 hex digits> "
                   "of the offset, so a stripped game's functions are named by address, as fn_008[0-3]* or "
                   "tenpex+0x824e*. Empty: off",
    .env = "RELIFT_TRACE_FN",
    .audience = RL_AUDIENCE_DEBUG,
},
{
    .key = "debug.gdb_wait",
    .type = RL_SETTING_BOOL,
    .label = "Wait for the debugger",
    .description = "With debug.gdb set, the game starts only once a debugger attached and continued",
    .env = "RELIFT_DEBUG_GDB_WAIT",
    .def_int = 0,
    .audience = RL_AUDIENCE_DEBUG,
},
{
    .key = "debug.snapshot",
    .type = RL_SETTING_INT,
    .label = "Diagnostic snapshot presents",
    .description = "In a development build, F12, holding Minus while clicking the right stick, or a "
                   "snapshot-now file in the save folder writes a snapshot folder (memory, GPU, batches, "
                   "threads, the picture and the settings) covering that many presents after the trigger. "
                   "0: no trigger works",
    .env = "RELIFT_DEBUG_SNAPSHOT",
    .def_int = 3,
    .min_int = 0,
    .max_int = 600,
    .audience = RL_AUDIENCE_DEBUG,
},
{
    .key = "debug.check_marks",
    .type = RL_SETTING_BOOL,
    .label = "Check write marks (debugging)",
    .description = "Debugging: pages a layer tracks by write marks are also write protected, as before marks, and "
                   "a write that faults on one and leaves no mark by the next collection but one is logged as an "
                   "unmarked write, with the host code that made it, once per site. Slower: every first write to "
                   "such a page after each collection faults",
    .env = "RELIFT_DEBUG_CHECK_MARKS",
    .def_int = 0,
    .audience = RL_AUDIENCE_DEBUG,
},
{
    .key = "debug.input_record",
    .type = RL_SETTING_STRING,
    .label = "Record input (debugging)",
    .description = "Debugging: <file> records what every input control read each guest frame, from the first frame on, as an "
                   "input script (<frame>+<frames>:<port>.<control>=<value> steps, programs' notes as #<frame> "
                   "lines), so RELIFT_INPUT_SCRIPT=@<file> plays it back. Empty: off",
    .env = "RELIFT_INPUT_RECORD",
    .audience = RL_AUDIENCE_DEBUG,
},
{
    .key = "debug.menu_shots",
    .type = RL_SETTING_STRING,
    .label = "Menu pictures (debugging)",
    .description = "Debugging: <folder> where an input script's menu.shot step writes the window as the player sees "
                   "it as window-<frame>.png (the game, with relift's menu over it when open) and relift's menu as "
                   "menu-<frame>.png. Empty: none",
    .env = "RELIFT_MENU_SHOTS",
    .audience = RL_AUDIENCE_DEBUG,
},
{
    .key = "debug.headless_size",
    .type = RL_SETTING_STRING,
    .label = "Headless window size (debugging)",
    .description = "Debugging: the window size, <width>x<height> in pixels, a run without a window draws relift's "
                   "menu and its window shots at. Empty: 1920x1080",
    .env = "RELIFT_HEADLESS_SIZE",
    .audience = RL_AUDIENCE_DEBUG,
},
```
<!-- /docgen:code -->

## Documented variables

<!-- docgen:output exec="sh scripts/docs/debug-settings.sh documented" -->
```text
| Variable | What it does |
|---|---|
| `RELIFT_TRACE_OS=1` | The guest layer logs every guest OS call and service request with arguments, result and time (Switch: every svc and IPC command) |
| `RELIFT_NVN_UI_DIFF=1`, `RELIFT_NVN_JITTER=0` | Diagnostic overrides for temporal scene upscaling on NVN. Force the logged fallback that snapshots the original scene and composites only pixels changed by late UI, or disable scene viewport jitter for an A/B. Normally UI is drawn at native resolution; only UI needing the original attachments and the draws after it use the difference path. With a camera-derived field and no game mask, FSR 3 uses its current and previous luma to flag unexplained changes at low velocity. |
| `RELIFT_NVN_MOTION_LOG=1`, `RELIFT_FG_FLOW=0` | When no guest upscaler supplies motion, the Switch NVN layer finds a scene camera from vertex uniforms and a 64x36 depth grid covering the scene viewport. It compares the first 16 draws of the snapshot's vertex program, then one in eight; a row must match in at least three quarters of the comparisons. The search worker ranks candidates on every seventh depth sample and scores the best three on the full grid. The replay thread holds a camera after three matching votes in the last eight checks that could tell; different vertex programs do not share votes. Once held, only its four uniform rows are tracked, starting with the first draw of its program. It stays until that uniform contains a different kind of matrix. Every 300 frames the log reports replay and worker cost and skipped pairs. `RELIFT_NVN_MOTION_LOG=1` logs each check; `=objects` also counts changes to per-draw inputs. With no camera or guest motion, frame generation can fall back to optical flow. `RELIFT_FG_FLOW=0` disables that fallback for diagnosis. |
| `RELIFT_PRESENT_TRACE=<file>` | The `video.present_trace` setting: one line per presented frame, `<handed over> <queued> <shown>` in host clock nanoseconds, where the device has VK_KHR_present_wait |
| `RELIFT_PROFILE=on\|off` | The `profile` setting, the hardware profile (`core/hwprofile.c`, `relift/hwprofile.h`). On (default): when the core's Vulkan device is up, relift measures the GPU (vendor, device, its own or shared memory from Vulkan's heaps and device type, matrix units, mesh shaders, whether DLSS can run), the CPU (threads, cores, fast cores) and RAM, never a list of models and never the OS alone, and picks defaults for every game: a memory tier (1 to 5: GPU memory up to 4.5, 6.5, 11.5, 13 GB and above; 1 on shared memory; at most 2 under 12 GB of RAM), then `picture.upscaler=dlss` with `picture.upscale_quality` performance, balanced or quality at tiers 2, 3 and 4-5 where DLSS can run, else the built-in `auto`, and `picture.upscale_scale` 2 at tier 1, 3 at tiers 2–3, or 0 (fit the window's picture area) at tiers 4–5. They sit under every other source of a setting (files, flags, environment, the player's choices), so a setting the player changed stays theirs when the hardware changes. The log line `profile: first start\|the same hardware\|the hardware changed: <why> (<hardware>)` names them; `<relift user folder>/profile.json` keeps the facts and a fingerprint (`RELIFT_PROFILE_FILE=<path>` puts it elsewhere). `RELIFT_PROFILE_VRAM_MB=<n>` takes the GPU's memory as n MB, to see another card's choice. Off: relift's own defaults (the log says what the profile would choose) |
| `RELIFT_GPU_PROFILE=1` | The `gpu.profile` setting: logs where each Switch 2 batch's GPU time goes, the time between batches and the presenter's GPU time. See "Profiling the GPU" below |
| `RELIFT_GPU_PROFILE_DRAWS=1` | Switch 2, debugging, with `gpu.profile`: a timestamp after every draw, so the ranking lists `draw <size> vs <program> fs <program>` with its GPU time and draws per present, and the by-kind line groups draws by target size. Valid where the pass runs in system memory (Turnip on the Adreno 740 does at 960x540: compare a pass's time with its draws' sum); the first draw of a pass also carries its load operations. Slows the game |
| `RELIFT_GPU_BREADCRUMBS=auto\|on\|off` | The `gpu.breadcrumbs` setting, NVN guests: one buffer marker after each draw and dispatch, so a lost or hung GPU's stop report lists the draws it started and did not finish (program keys, command set, parameters). `auto` (default) is on for AMD GPUs only, where it measured about 80 ns a draw; on NVIDIA it costs about 0.2 us a draw, so use `on` there to hunt a hang |
| `RELIFT_GPU_PROFILE_MEMORY=1` | The `gpu.profile_memory` setting, every guest with a GPU layer (the Switch and Switch 2 NVN layer fills it today), with `gpu.profile`: also logs which memory each timed pass and dispatch binds, where it lives, what it costs, the transfers and full-readback fallbacks, and per pool the GPU reads and writes against the CPU pages written. See "GPU memory report" below |
| `RELIFT_RENDERDOC_CAPTURE=<present>[:<frames>]` | The `renderdoc.capture` setting, for every guest. When the program runs under RenderDoc (its library loaded by renderdoccmd or qrenderdoc, or by its Vulkan layer with `ENABLE_VULKAN_RENDERDOC_CAPTURE=1` once the first Vulkan instance is made), start a frame capture before frame `<present>` (counting guest presents from 1; frame k ends at present k) and end it after `<frames>` frames (default 1). With `file` it captures the next present each time a file named `capture-next` appears in the capture folder (`touch <folder>/capture-next` from a shell or a script; the program removes it), so a capture can be taken at a moment found by watching. A present is counted where a guest hands a finished frame to the shared presenter (`rl_window_present_rgb`, the GPU present slots) and, for a Switch run with no window, in the graphics layer; it works without a window. Only Vulkan work is captured: a guest that draws on the CPU shows nothing but the presenter's own passes, and a run with no window and no Vulkan device has nothing to capture. See "Capturing with RenderDoc" below |
| `RELIFT_PRESENT_CAPTURE=<folder>[:<every>][:<from>-<to>]` | Debugging: the `present.capture` setting, for every guest. Writes the window's pictures exactly as they reach the screen (the swapchain image after relift's scaling, picture passes and overlays) as `<folder>/present-<frame>-d<draw>.png`, every `<every>`th draw, only for the frames handed to the window from `<from>` to before `<to>` when given (frames count presents, so overlay redraws cannot shift the range), with a log line per file naming the source (slot, host pixels or still), sizes, formats, placement, sampling and the overlay. Each capture waits for the GPU. Unlike `RELIFT_VK_CAPTURE`, which reads the guest's own image, this shows what the presenter made of it |
| `RELIFT_PRESENT_FLASH=<folder>[:<threshold>]` | Debugging: the `present.flash` setting, for every guest. Reads back every new frame the window shows, signs it for the frame jump detector (`core/framejump.h`) and, when one frame differs sharply from the frames on both sides while those two agree, writes the three as `<folder>/flash-<frame>/present-<n>.png` with `flash.json` (the differences; threshold in luminance steps, default 10; at most 8 per run). Each new frame waits for the GPU. The NVN layer's `RELIFT_NVN_FLASH` adds per-image thumbnails for Switch games. Code: `core/flashwatch.c` |
| `RELIFT_RENDERDOC_DIR=<folder>` | The `renderdoc.capture_dir` setting: where the captures are written, as `<folder>/<app>_capture.rdc`. Empty (default): the `captures` folder of the user data folder (`~/.local/share/<app>/captures` on Linux) |
| `RELIFT_DEBUG_GDB=<port>` | The `debug.gdb` setting: a GDB remote-protocol server on `127.0.0.1:<port>`. gdb or lldb attach with `target remote :<port>` and see the guest's threads (`info threads`, with each thread's state and the lifted function at its pc), its registers (A64: x0-x30, sp, pc, cpsr, v0-v31, fpsr, fpcr, tpidr, tpidrro) and its memory by guest address. Attaching or interrupting stops every guest thread at its next safe point (a system call, a runtime entry or a preemption check); `continue` runs it on, `detach` leaves it running. `monitor sym <address>` names the lifted function at a guest address. In the program everywhere but Windows and iOS, except player packages (an AppImage, a signed .app, an iOS app, an APK signed with the project's key), which relift builds with `RL_NO_DEBUG_STUB`; on a phone reach it with `adb forward tcp:<port> tcp:<port>`. 0 (default): off. See "Debugging guest code with gdb" below |
| `RELIFT_TRACE_FN=<globs>` | The `debug.trace_fn` setting, in a development build (`relift run --trace <glob>` sets it): the entry of every lifted function matching one of the comma separated globs is logged as a `trace` line with the function, its first three argument registers and, where the CPU keeps a frame chain, `from <caller>, <caller's caller>` (return addresses). A glob is tried against the host symbol, the guest name, `module+0x<offset>` and `fn_<8 hex digits>` of the offset, so a stripped game is traced by address (`fn_008[0-3]*`, `tenpex+0x824e*`) |
| `RELIFT_DEBUG_GDB_WAIT=1` | The `debug.gdb_wait` setting: with `debug.gdb`, the game starts only once a debugger attached and continued |
| `RELIFT_DEBUG_SNAPSHOT=<n>` | The `debug.snapshot` setting: the number of presents a diagnostic snapshot covers after its trigger (default 3). 0: no trigger works. Built in wherever the GDB server is (dev, lane and debug-key builds, never player packages). See "Diagnostic snapshot" below |
| `RELIFT_DEBUG_CHECK_MARKS=1` | The `debug.check_marks` setting: pages a layer tracks by write marks (the NVN layer's capture pages, `nvn_track_add_marks`) are also write protected, as before marks, and a write that faults on one and leaves no mark by the next collection but one is logged once per site as `write marks check: unmarked write by ... at <module>+<offset> (return ..., caller ...)`; the `captures per present` line counts the faults checked and the unmarked writes. Slower: every first write to such a page after each collection faults. Off: no cost |
| `RELIFT_VK_CAPTURE=<dir>[:N]` | Debug: write every Nth presented guest swapchain image (default every one) as `<dir>/frame-<number>-<ms>ms.png`. Vulkan guest swapchains use the guest clock since the first present, independently of the frame window; NVN keeps its own capture timestamps. Each capture waits for the GPU, so it slows the game; off when unset |
| `RELIFT_VK_CAPTURE_WINDOW=<from>-<to>` | Debug: with `RELIFT_VK_CAPTURE`, capture every present from number `from` up to (not including) `to` instead of every Nth. Where the guest layer knows when the game's scene draws (Switch NVN: the game's scene upscale pass, replaced or its own, or its DLSS call), the numbers count from the first present after the scene first drew, so a longer load (a cold pipeline cache) cannot put its black screen in the window; the log says which presents that is, and warns when no scene has drawn by present `to`. Files keep the present's own number |
| `RELIFT_UPSCALER_DUMP=<folder>:<first>[-<last>]` | Debug: the FSR 2, FSR 3, and Arm ASR upscalers write every image of their own (lock status, reconstructed previous depth, dilated motion vectors, reactive masks, luma history, accumulation, internal upscaled color, relift's transparency and composition mask) and the frame's constants after evaluations `first` to `last` (each upscaler counts its evaluations from 1; at most 16) into `<folder>` as raw files with a manifest; `runtime/tools/fsr_dump.py` makes PNGs of them and prints every image's values at a pixel |
| `RELIFT_NVN_HANG_LOG=1` | Debugging: if the Vulkan device is lost, log unfinished texture layout moves with their pool spans and any later overlapping guest page changes or retained-import releases. Each history holds the last 64 entries. Off by default. |
| `RELIFT_NVN_TRACE_IMAGES=nonfinite` | With `RELIFT_NVN_TRACE`, count NaN or infinite texels in the first mip of each supported float color target and storage image after a command. Skip normal pre-image and storage-buffer dumps; save a bounded number of post-images only when a count rises. The default trace is unchanged. |
| `RELIFT_NVN_TRACE_INSTANCES=<count>` | Limit a frame trace to direct or indexed draws with this instance count, keeping the original command indices. The `vertex_buffers` array on each traced draw gives each bound stream’s slot, GPU address, size, stream state and pre-draw bytes (`pre`), subject to the same 64 MiB cap as other buffers. |
| `RELIFT_NVN_TRACE=<dir>:<present>[:<frames>]` | Switch 2, debugging: write one frame of the NVN layer's draws and dispatches to `<dir>/frame-<n>/`, starting at the first present at or past `<present>` and covering `<frames>` frames (default 1). `INCOMPLETE` remains in the frame directory until the next present closes both command logs successfully. Discard frames with this marker, including captures interrupted by a stall watchdog while the trace is still growing. `trace.jsonl` has a line per draw, mesh draw (kind `mesh`, with its first task and task count as `first` and `count`) or dispatch: the programs, render targets, fixed-function and dynamic state, every bound uniform and storage buffer with its GPU and guest address, the pushed constants, and every texture and image it binds with its host image, format, size, view and swizzle, and for a texture the host sampler it was bound with (`sampler`: id, filters, wraps, LOD bias, LOD clamp, anisotropy). `bufs/` and `imgs/` hold the bytes the lines name, before and after the command (images: every level and layer, level 0 first, in the host image's format; volumes only level 0), each file named by a hash so a range that did not change is written once. Every traced command submits the batch before and after it, so the game runs slowly and only the traced frames pay. `RELIFT_NVN_TRACE_GBUFFER=1` starts it at the first frame after one that drew into four or more render targets at once, since the present a scene reaches varies between runs. `tools/nvn_trace.py` reads a trace |
| `RELIFT_NVN_TRACE_WATCH=<guest hex>:<size>` | Switch 2, debugging: watch a guest range. Each change is logged (`nvn-watch`, with the present and the command that first sees it) and, inside a traced frame, is a `watch` line naming the command after which it changed (`cpu` for a change between commands) |
| `RELIFT_NVN_GPU_TRACE=1` | Switch 2, debugging: bind the trace buffer of trace-mode translations (`relift shaders <build> [--math exact|native|both] --trace <key prefix>:<condition> --trace-dir <dir>`, run with `RELIFT_NVN_TABLES=<dir>` and `RELIFT_NVN_TABLE_STAMP=allow`). Select the same math mode at run time with `RELIFT_GPU_MATH`; `both` writes a separate trace table and stamp for each mode. After each dispatch of a traced compute program the layer logs (`gpu-trace`) every instruction whose register write met the condition (NaN, infinity, denormal, or any value of a watched register), with the value, the values it read, the invocation, and which came first in time; at the first dispatch with hits it also logs the present's NVN commands so far and the compute uniform bindings. At most 64 hits a dispatch are shown, in program order: `RELIFT_NVN_GPU_TRACE_LINES=<n>` changes the limit and `RELIFT_NVN_GPU_TRACE_PCS=<from>-<to>` (hex) shows only the instructions in that range. Compute, vertex, fragment, task and mesh programs; each stage records into its own region, so several stages trace in one draw (a vertex hit names its vertex and instance, a fragment hit its pixel). The condition `miss` records each global access whose address lies in no pool or storage slot, which goes to the device as a raw guest address (`miss address low` with the high word as its source); `--trace '*:miss'` traces every program. The condition `handle` records the handle word of each texture or surface read through a register handle and also sets the texture id's bit in a bitmap; after each traced draw or dispatch the layer takes the bitmap and logs a line per present (`gpu-trace handle ids present <n>`): the ids read, the ids no earlier present read with their host images' device memory and the part held as decoded ASTC (with its guest bytes), and the ids read in the run so far. `RELIFT_NVN_GPU_TRACE=ids` logs only those lines, not the per-draw reports |
| `RELIFT_NVN_CHECK_ADDRS=1` | Switch 2, debugging: before each draw and dispatch, a storage buffer slot of its programs whose range is not inside one current memory pool is logged once per program and slot (`nvn-check`), with the program, stage, slot and range |
| `RELIFT_NVN_FLASH_WHITE=<points>` | With `RELIFT_NVN_FLASH`, also capture when an edge-connected near-white region first reaches this many samples on the 64x36 grid (1–2304, default off; Y ≥ 220, Cb and Cr within 16 of neutral). A growing disc can last many frames without being a single-frame jump. Set `RELIFT_NVN_FLASH_BURST_FROM=<present>` to skip earlier scenes. |
| `RELIFT_NVN_FLASH=<dir>[:<threshold>]` | Switch 2, debugging: catch a single wrong frame between correct ones. Each present gets a 64x36 luminance signature; a present that differs from both neighbours by at least `<threshold>` luminance steps (mean absolute difference, default 10) while the neighbours agree saves `<dir>/flash-<n>/`: the presented pictures of presents n - 1 to n + 1, a thumbnail sheet of every image each of them wrote in order (render passes, texture clears, dispatches, copies, uploads, alias syncs, upscaler outputs) with a JSON line per thumbnail, and each present's trace lines (as `RELIFT_NVN_TRACE`'s, plus notes for images made and freed, uploads, copies, alias syncs and write-backs), kept in memory for the last 4 presents and written only on a trigger. Works headless too. `RELIFT_NVN_FLASH_AT=<n>[,<n>...]` saves the named presents and their neighbours regardless of signature once the following present arrives. Costs a copy and a synchronous readback per present. `tools/nvn_flash.py <dir>/flash-<n>` names the first image whose thumbnail jumped and the trace lines before it; `tools/flash_loop.sh` runs a game again and again until the trigger fires |
| `RELIFT_NVN_DIFF=<dir>[:<detectors>]` | Switch 2, debugging: differential capture of intermittent GPU corruption. Every compute dispatch of the last 2 frames is recorded into a device-local arena (`RELIFT_NVN_DIFF_MIB`, default 1536 per frame) by copies in the frame's own batches: the bytes of every bound range (storage buffers, user uniform banks, compute bases) and texture the frame had not touched yet, and after each dispatch every range and storage image it may write. `RELIFT_NVN_DIFF_KEYS=<hex prefix>[,...]` limits it to those programs. A trigger (core `trigger.h`) names a bad present: `zband` (thin runs of exact black over content the present before, the default detector), `jump` (a one-frame luminance outlier), `none`, plus `RELIFT_TRIGGER_AT=<present>[,...]`, `RELIFT_TRIGGER_FILE=<path>` (touch it) and the flash trigger. Scheduled and file triggers also work headless, without a presenter. The named frame goes to `<dir>/diff-<present>/` (at most `RELIFT_NVN_DIFF_MAX`, default 3). `tools/nvn_diff.py` replays its dispatches from their captured inputs on the GPU (krun, repeated) and on the SPIR-V interpreter, compares every output word for word with the game's, and names the first divergent dispatch with a verdict: sync (the game alone differs), race (the replays differ), translation (GPU and interpreter differ). `RELIFT_NVN_DIFF_EXACT=<hex prefix>[,...]` also copies every input of those programs just before and again just after them, and the tool names any input that changed between the earlier dispatches and the start, or during the dispatch (a writer outside the captured dispatches). For a translation or race verdict, `tools/spv_log.py` builds a value log of one invocation, and the tool runs it on the GPU and on the interpreter. The first value that differs is reported with its SPIR-V id and guest PC. Images that differ only by unorm rounding are reported as `within_rounding`, and texels that are exact zeros only in the game's output as `zero_only_in_first`... [truncated]
| `RELIFT_NVN_POOL_LOG=1` | Switch 2, debugging: one `nvn-pool` log line per memory pool made and finalized (object, memory, size, flags, backend, GPU address alignment, GPU address last), per texture the driver initializes or refuses (target, format, size, levels, flags, pool, offset, storage, the driver's storage size and alignment) and per texture id registered (texture, storage, format, size). Two runs with different `nvn.memory` compare with `grep nvn-pool log | sed 's/ gpu 0x.*//'` and diff: the first differing line is the first guest-visible difference |
| `RELIFT_NVN_CAPTURE_STATS=1` | Switch 2, measuring: how much a capture at each queue submit and CPU event signal would copy. Every pool the device uses in place has its pages write-tracked, and at each submit and signal the pages written since the last one are taken and counted. Every 5 s a `capture per present` line gives the bytes, the runs, the takes, the largest take, the time the takes cost (with the attribution to pools), the write faults and the pools written most. The tracking adds a write fault per 64 KiB group written between takes (one measured scene: ~455 per present, ~4 ms) |
| `RELIFT_NVN_READ_STATS=1` | Switch 2, measuring: every CPU read the NVN replay makes of guest memory (`nvn_rd`) is counted against the capture take of the work it replays. Every 5 s a `replay reads per present` line gives the reads and bytes, the reads that touch a page the guest wrote after their take (where reading live differs from reading as submitted, by page), of those the ones whose bytes at the take a kept capture holds and how many of them differ from the live bytes, the late ones (no kept capture has the page as at the take), the reads of untracked pages, the reads by inline replay, the MiB of pages tracked for captures and the most takes a counted read was behind the guest; a `replay reads per present by site` line gives the same per read site (file:line and what it reads), sites with the most newer reads first. Costs a page walk per read, and a copy and compare per newer read |
| `RELIFT_NVN_DRAIN_STATS=1` | Switch 2, measuring: every NVN proc that drains the replay worker (RELIFT_NVN_ASYNC_REPLAY) is counted, with or without the worker. Every 5 s a `draining procs per present` line gives each one's calls, the calls that found work pending and the time they waited: what a render thread with no drains must turn into jobs |
| `RELIFT_GPU_PROFILE_DUMP=<file>` | Switch 2, with `RELIFT_GPU_PROFILE`, measuring: while `<file>.on` exists, every batch's profile intervals (GPU start and end, label) and its host submit time go to `<file>`, to put GPU counters sampled by another tool on the profile's labels |
| `RELIFT_NVN_STATS=<file>` | Switch and Switch 2, debugging: at exit, write which NVN procs the game looked up and called (kind impl, zero, recorded, missing or driver) and, per command, how many were recorded and how each replay went (ok, ignored, partial, stopped, unhandled); lines with a gap are flagged `gap`. `tools/nvn_stats.py <game>=<file> ...` merges several games into one table of the gaps, ranked by how many games hit each |
| `RELIFT_INPUT_SCRIPT=<steps>` | Debugging only: hold port controls at guest frames so a run needs nobody at the controls. Comma separated `<frame>[+<frames>]:<port>.<control>[=<value>]`, for example `600:p1.plus,900+10:p1.a,1200+30:p1.lstick_y=-1`. Prefix either number with `p` to count presents instead (e.g. `p300+p120:p1.plus`); a step holds the control at the value (default 1) for the frames (default 6) and replaces what its bindings read. Switch and Switch 2 count vi vsyncs since boot (1/60 s each, independent of how fast the host presents); GBA, DS and N64 count video frames. `<frame>:set:<key>=<value>` sets a setting at that frame, as a settings screen would while the game runs. `<frame>:mouse.x=<0..1>`, `mouse.y`, `mouse.left` (and right, middle, back, forward) and `mouse.wheel=<-1..1>` drive the pointer a game's menus read, with no window too. `key.<name>` holds a host keyboard key (names as in a `key:` binding). `@<path>` follows a file that a driver appends steps to. Switch also reads `console.docked` and `console.handheld` (switch the console mode) and `console.unfocused` (the game is out of focus while held, as when its window loses focus) and `console.close` (the window is closed, as its X or Leave game does: a program without LockExit ends, one with it is sent the exit request and ended after 15 s if it stays). See docs/reference/input.md |
| `RELIFT_LOG=debug\|info\|warn\|error` | Lowest log level printed |
| `RELIFT_SCHED_QUEUES=first:last` | On each Switch scheduler reselection in this inclusive frame range, log the monotonic ns, each core's selection, holder and pin before balancing that core, then scheduled and suggested threads in priority order with affinity, active and held core, state, runnable flag, wait kind and migration decision. `fallback` means a selected source with a replacement, considered only if no unselected candidate exists. Use narrow ranges: logging holds the kernel lock. |
| `RELIFT_SCHED=free\|stats` | Debugging only. `free`: Switch guest threads run freely on host threads, ignoring priorities and cores (the old behavior, for comparisons). `stats`: log scheduler hand-overs, preemptions and the longest preemption delay once a second |
| `RELIFT_NVN_BATCH_LOG=1` | Switch 2: one log line per host batch with when it was handed to the driver (host clock) and when the device ran it (device clock, so only differences inside one present mean anything): shows where the GPU waits for the replay and where a present's batches overlap the CPU. Needs the GPU timestamps (`gpu.profile` off is fine) |
```
<!-- /docgen:output -->

## Variables with a source comment only

<!-- docgen:output exec="sh scripts/docs/debug-settings.sh source" -->
```text
| Variable | Read in | First line of its doc comment |
|---|---|---|
| `RELIFT_AUDIO_STATS` | `runtime/core/audio.c` | RELIFT_AUDIO_STATS=1 (anything but empty or 0): logs each stream's rate, frames written, underruns, drops and queue depth periodically. |
| `RELIFT_COMPILE_CHECK_FAULT` | `runtime/guests/switch/nvn/tools/compile_check.c` | A self-test aid: RELIFT_COMPILE_CHECK_FAULT=<index>:crash or <index>:hang makes the child die or stall on that |
| `RELIFT_COMPILE_CHECK_RECORDED` | `runtime/guests/switch/nvn/tools/compile_check.c` | (none) |
| `RELIFT_DEBUG_GLX` | `runtime/gpuapi/lp64/egl_hand.c` | RELIFT_DEBUG_GLX=1 logs every GLX call that creates, binds or presents (a debugging aid). |
| `RELIFT_EMBED_DEBUG_STRINGS` | `runtime/guests/windows/embed/services.h` | (none) |
| `RELIFT_EMBED_TASK_TRACE` | `runtime/guests/windows/embed/services.h` | (none) |
| `RELIFT_EMBED_VK_TRACE` | `runtime/guests/windows/embed/vk.h` | RELIFT_EMBED_VK_TRACE=1 names every command the driver fails, on stderr. |
| `RELIFT_FP_SLOW_STATS` | `runtime/cpus/arm64/fp_slow.c` | RELIFT_FP_SLOW_STATS=1 counts the calls of rl_fp_slow by instruction (its register fields cleared) and FPCR, and prints |
| `RELIFT_GC_DUMP` | `runtime/guests/gc/gxvk.c` | Reads RELIFT_GC_DUMP=<dir>:<N>[,<N>...]; the last ':' splits, so a Windows drive letter is kept. |
| `RELIFT_GC_DUMP_RAW` | `runtime/guests/gc/run/gcmain.c` | RELIFT_GC_DUMP_RAW=1 captures pre-conversion EFB copies instead of the VI-selected XFB. |
| `RELIFT_GC_GX_TRACE` | `runtime/guests/gc/run/gcmain.c` | (none) |
| `RELIFT_GC_IDLE_TRACE` | `runtime/guests/gc/run/run.c` | Whether RELIFT_GC_IDLE_TRACE is set; read once. |
| `RELIFT_GC_IO_TRACE` | `runtime/guests/gc/run/run.c` | Whether RELIFT_GC_IO_TRACE is set; read once (the accessors run for every device access). |
| `RELIFT_GC_STATS` | `runtime/guests/gc/run/gcmain.c` | (none) |
| `RELIFT_GL_DUMP` | `runtime/gpuapi/lp64/egl_hand.c` | RELIFT_GL_DUMP=<folder>[:<every>] writes every <every>th (default 1) frame a window surface presents as |
| `RELIFT_GUEST_WRITE_WATCH` | `runtime/guests/switch/nvn/nvn_watch.c` | The guest write watch, a debug tool: RELIFT_GUEST_WRITE_WATCH=<addr>:<len>[,<addr>:<len>...] (hex with 0x, |
| `RELIFT_HUD_LOG` | `runtime/core/hud.c` | Logs a pane's change of plan, while RELIFT_HUD_LOG has some left. |
| `RELIFT_N64_TRACE` | `runtime/guests/n64/run/n64main.c` | (none) |
| `RELIFT_NVN_CAPTURE_DIFF` | `runtime/guests/switch/nvn/nvn_capture.c` | RELIFT_NVN_CAPTURE_DIFF=1: pages copied, and of them equal to the page in the newest older capture holding it, |
| `RELIFT_NVN_CODE_WAIT_LOG` | `runtime/guests/switch/nvn/nvn_vk.c` | For RELIFT_NVN_CODE_WAIT_LOG: the program (key prefix) and the line that first set all. |
| `RELIFT_NVN_DIFF_EXACT` | `runtime/guests/switch/nvn/nvn_diff.c` | RELIFT_NVN_DIFF_EXACT: programs whose every input is copied just before and again just after them. |
| `RELIFT_NVN_DIFF_KEYS` | `runtime/guests/switch/nvn/nvn_diff.c` | the dispatch's place in the submit order are kept on the CPU. RELIFT_NVN_DIFF_KEYS=<hex prefix>[,...] limits the |
| `RELIFT_NVN_DIFF_MAX` | `runtime/guests/switch/nvn/nvn_diff.c` | RELIFT_NVN_DIFF_MAX=<n>: the most captures one run saves (default 3). |
| `RELIFT_NVN_DIFF_MIB` | `runtime/guests/switch/nvn/nvn_diff.c` | (RELIFT_NVN_DIFF_MIB each, default 1536) by commands in the frame's own batches, with no extra submit: |
| `RELIFT_NVN_DISPATCH_LOG` | `runtime/guests/switch/nvn/nvn_draw.c` | RELIFT_NVN_DISPATCH_LOG=<key prefix>: the program keys whose dispatches are logged (dispatch_log). |
| `RELIFT_NVN_DRAW_PHASES` | `runtime/guests/switch/nvn/nvn_draw.c` | RELIFT_NVN_DRAW_PHASES: instructions in the registered sync's parts (pending, sweep, alias syncs) and sweeps. |
| `RELIFT_NVN_DUMP_UPLOAD` | `runtime/guests/switch/nvn/nvn_vk.c` | RELIFT_NVN_DUMP_UPLOAD=format:width:height:path writes the guest bytes of the first image of that format and size |
| `RELIFT_NVN_FLASH_AT` | `runtime/guests/switch/nvn/nvn_flash.c` | RELIFT_NVN_FLASH_AT=<present>[,...]: those presents are saved as a flash (their neighbours and every image |
| `RELIFT_NVN_FLASH_BURST_FROM` | `runtime/guests/switch/nvn/nvn_flash.c` | of the jump detector cannot catch. RELIFT_NVN_FLASH_BURST_FROM=<present>: none before that present (a title's |
| `RELIFT_NVN_GPU_TRACE_LINES` | `runtime/guests/switch/nvn/nvn_draw.c` | Which hits a GPU trace report shows: at most RELIFT_NVN_GPU_TRACE_LINES of them (default 64), those whose |
| `RELIFT_NVN_GPU_TRACE_PCS` | `runtime/guests/switch/nvn/nvn_draw.c` | instruction lies at RELIFT_NVN_GPU_TRACE_PCS=<from>-<to> (hex, inclusive; default every one), so a report can reach |
| `RELIFT_NVN_HANDLE_STATS` | `runtime/guests/switch/nvn/nvn_draw.c` | RELIFT_NVN_HANDLE_STATS: the full sweeps since the last report by program key, stage and why (0 untraced, |
| `RELIFT_NVN_IMAGE_WATCH` | `runtime/guests/switch/nvn/nvn_vk.c` | RELIFT_NVN_IMAGE_WATCH=format:width:height logs each write to a host image of that format and size (or whose size |
| `RELIFT_NVN_KIND_STATS` | `runtime/guests/switch/nvn/nvn_vk.c` | RELIFT_NVN_KIND_STATS=1: per-op replay time (wall, and the part spent blocked on a device fence) and counts, |
| `RELIFT_NVN_LAYOUT_LOG` | `runtime/guests/switch/nvn/nvn_tex.c` | (none) |
| `RELIFT_NVN_LOCK_LOG` | `runtime/guests/switch/nvn/nvn_vk.c` | RELIFT_NVN_LOCK_LOG=1: who waits for the NVN lock (the calling function and whether it is the replay worker), summed and logged every 2000 waits. |
| `RELIFT_NVN_MEM_CHECK` | `runtime/guests/switch/nvn/nvn_mirror.c` | RELIFT_NVN_MEM_CHECK: 0 off, 1 on, 2 stop; the first violation's text, and the test forcing |
| `RELIFT_NVN_MOTION_DUMP` | `runtime/guests/switch/nvn/nvn_motion.c` | RELIFT_NVN_MOTION_DUMP: the folder each check is written to, or empty. |
| `RELIFT_NVN_POOL_DUMP` | `runtime/guests/switch/nvn/nvn_pools.c` | With RELIFT_NVN_POOL_DUMP=<file>, the latest piece set the pool table was written for, one line per piece |
| `RELIFT_NVN_PRESENT_LOG` | `runtime/guests/switch/nvn/nvn_vk.c` | RELIFT_NVN_PRESENT_LOG=1: notes window present n of texture idx, the last acquired index (nvn_vk.c). |
| `RELIFT_NVN_REPEAT_STATS` | `runtime/guests/switch/nvn/nvn_vk.c` | RELIFT_NVN_REPEAT_STATS=1 (with RELIFT_NVN_KIND_STATS): the repeat count, which hashes every set it runs. |
| `RELIFT_NVN_SET_LOG` | `runtime/guests/switch/nvn/nvn_cmd.c` | RELIFT_NVN_SET_LOG=1: a log line when a command set ends recording and when it is submitted, to read how long a set waits between. |
| `RELIFT_NVN_STUTTER_LOG` | `runtime/guests/switch/nvn/nvn_vk.c` | RELIFT_NVN_STUTTER_LOG=<ms> (default off; 1 means 50): a present that came more than that many ms after the |
| `RELIFT_NVN_TRACE_GBUFFER` | `runtime/guests/switch/nvn/nvn_trace.c` | RELIFT_NVN_TRACE_GBUFFER (set to any value): with RELIFT_NVN_TRACE, trace only the presents whose frame drew a wide-target pass (the G-buffer pass of a deferred renderer). |
| `RELIFT_NVN_TRACE_WATCH_POISON` | `runtime/guests/switch/nvn/nvn_trace.c` | RELIFT_NVN_TRACE_WATCH_POISON=<hex word>: the word the watched range is filled with at each present (0: off). |
| `RELIFT_NVN_UFFD_WATCH` | `runtime/guests/switch/nvn/nvn_watch.c` | (none) |
| `RELIFT_NVN_WATCH_MAP_ANY` | `runtime/guests/switch/nvn/nvn_watch.c` | RELIFT_NVN_WATCH_MAP_ANY=1: any map change anywhere makes every watch changed (the path before). |
| `RELIFT_OBJECT_MOTION_DUMP` | `runtime/guests/switch/nvn/nvn_objmotion.c` | RELIFT_OBJECT_MOTION_DUMP=<dir>[:<every>]: every <every> frames (default 60) the motion image after the |
| `RELIFT_ORBIS_CHECK_SAMPLES` | `runtime/guests/orbis/pm4.c` | (none) |
| `RELIFT_ORBIS_CHECK_WAITS` | `runtime/guests/orbis/pm4.c` | (none) |
| `RELIFT_PIPE_STATS` | `runtime/guests/switch/nvn/nvn_pipe.c` | RELIFT_PIPE_STATS: the driver's statistics and the dispatch's shape, once per pipeline |
| `RELIFT_PROFILE_FILE` | `runtime/core/hwprofile.c` | (none) |
| `RELIFT_PROFILE_VRAM_MB` | `runtime/core/hwprofile.c` | (none) |
| `RELIFT_SCHED_YIELD_CACHE` | `runtime/guests/switch/ksched.c` | (none) |
| `RELIFT_SEGACD_PRG_TRACE` | `runtime/guests/segacd/run/segacdmain.c` | (none) |
| `RELIFT_SELF_WRITE_LOG` | `runtime/core/codewatch.c` | RELIFT_SELF_WRITE_LOG, open for appending, or -1. |
| `RELIFT_STATS` | `runtime/core/rtcode.c` | Logs the engine's and the code watch's counters (RELIFT_STATS=1 runs print it at exit). |
| `RELIFT_VB_IRQ_LOG` | `runtime/guests/vb/vbrun.c` | (none) |
| `RELIFT_WIIU_DUMP` | `runtime/guests/wiiu/gx2.c` | - RELIFT_WIIU_DUMP=DIR: write DIR/tv-NNNN.png and DIR/drc-NNNN.png of the |
| `RELIFT_WIIU_DUMP_FRAMES` | `runtime/guests/wiiu/gx2.c` | scan buffers each flip shows; RELIFT_WIIU_DUMP_FRAMES=a,b,c only those flips. |
| `RELIFT_X64_NATIVE_TRACE` | `runtime/cpus/x64/native_linux.c` | (none) |
| `RELIFT_XBOX_TRACE` | `runtime/guests/xbox/kernel.c` | the program with a report naming it. RELIFT_XBOX_TRACE set in the environment |
```
<!-- /docgen:output -->

## Log level

`RELIFT_LOG` and the `[relift <level> <area>]` prefix of each line are
described in [the C runtime](../../runtime/README.md). A line with the area
`gdb`, `capture`, `snapshot`, `vulkan` or `window` names what the debugging
aids above did in a run.