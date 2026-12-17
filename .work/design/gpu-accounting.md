# GPU accounting for every guest (dev builds)

Status: design 2026-12-08 (lane gpu-accounting). Dev-only debug facility, not a setting. Compiled out under
`RL_NO_DEBUG_STUB` (player packages). Same code on Linux, Windows, macOS, Android, iOS: no dlopen-only path, no JIT,
no writable+executable memory; wrappers are plain static C functions.

Why: Ocarina's image made and dropped every ~1.5 presents cost 2.1 ms/present and took weeks to find
(lanes/ls-vs-rl, lanes/oot-alloc); a sampled timer hid a 61 us submit; frame attribution's own ~2.4 ms/present was
never measured. Today all of this is Switch-only (nvn_memsites.c, nvn_vkcalls.c, frame-attr, drain-why).

## (a) One wrap point: `rl_hostlib_vulkan_gipa()`

Every Vulkan entry point relift calls comes from `rl_hostlib_vulkan_gipa()` (core/hostlib.c), the host loader's
vkGetInstanceProcAddr (or the linked one under `RL_VULKAN_LINKED`, iOS/macOS). Device functions come from its
vkGetDeviceProcAddr. So the wrap point is there, not at each vkCreateDevice: in dev builds it returns
`rl_vkacct_gipa` (core/vkacct.c). That gipa answers `vkGetDeviceProcAddr` with `rl_vkacct_gdpa`, and both answer the
tracked create/destroy entry points with wrappers. The wrappers find the real function per VkDevice (their first
argument; up to 8 devices, learned when gdpa loads them, else the instance-level trampoline). A device made in the
future is covered without touching its creation code. Sites it covers (checked by grep of every vkCreateDevice and
GetDeviceProcAddr user):

| device / user | where made or loaded | how it reaches the wrap |
|---|---|---|
| core shared device (NVN, Wii U, GameCube, GB/GBA present, n64 window) | core/vkdev.c make_device (`d->vkGetDeviceProcAddr` from `g_dev.gipa = rl_hostlib_vulkan_gipa()`) | gipa -> gdpa |
| guest Vulkan's own device (Switch vk, i386) | gpuapi/vk/vk_core.c vkh_vkCreateDevice + vkf_load_device (`vkf.gipa` from rl_vk_init) | gipa -> gdpa |
| guest Vulkan on the core's device | gpuapi/vk/vk_share.c vkf_share_device_take; vk_props.c / guests/switch/vk/vk_queue.c only validate | same table as above |
| NVN layer table g.fns | guests/switch/nvn/nvn_vk.c bring_up: `g.fns.f[VKG_vkGetDeviceProcAddr]` on core->device | gipa -> gdpa (memsites/vkcalls stack on top) |
| Wii U GX2 | guests/wiiu/gx2_vk.c: `g.d->vkGetDeviceProcAddr` (core's) | core's gdpa |
| GameCube GX | guests/gc/gxvk.c: `d->vkAllocateMemory`, `g->f.*` (core's) | core's gdpa |
| core present, upscalers, DLSS, FFX, n64 renderer, SDL | present.c, upscale.c, dlss.c, ffx.c, n64main.c, window_sdl3.c | gipa |

Linked Vulkan (iOS/macOS MoltenVK, `RL_VULKAN_LINKED`, set by relift/src/runtime_link.rs and the Makefile) is a
branch inside the same function, so it is wrapped too; a grep finds no direct `vk*` call outside generated/test code.
Not covered: SDL's own gipa (window_sdl3.c desktop, used only by SDL for surface calls), a test that passes its own
`rl_vk_config.gipa` (tests call `rl_vkacct_wrap_gipa` to opt in), and memory a driver allocates on its own
(pipelines' internal memory, swapchain images). A layer that wraps the table again above the accounting (NVN's
memsites and vkcalls) passes its caller down with `rl_vkacct_from(at)` so the site stays the caller's.

## (b) Object churn per present, with an always-on alarm

Tracked: device memory (bytes exact), images (texels x layers x mips from the create info), buffers (bytes), image
views, samplers, descriptor pools, descriptor sets (count, frees and pool resets), pipelines (graphics + compute,
count), command pools. Key = (kind, return address of the wrapper). A live-handle hash maps each handle to its site
so destroys land on the creating site. Per site: created / destroyed / bytes, for the current present, the first
`warm-up` presents and the steady state since.

Present boundary: `rl_vkacct_present()` from core/present.c count_present (every guest presents through it; the
offscreen backend fakes the swapchain under it, so headless runs count too).

**Churn alarm** (on by default in dev builds, `RELIFT_VK_CHURN=0` off). Each window of 300 presents
(`RELIFT_VK_CHURN_WINDOW`) lists every site that made device memory, images, buffers or pipelines in it, ranked by the
measured time of its create and destroy calls: `vk churn:` (warn) at 0.1 ms/present or more, `vk churn site:` (info)
below, each with function+offset (rlx+0x.. too), made and destroyed per present, % of presents, bytes (texels for
images) and ms/present, then `vk accounting cost: <us>/present`. No one-shot latch and no warm-up: a load shows while it
lasts and goes away, steady churn shows in every window, slow churn under 0.1 ms/present still gets its line. (A
one-shot rate alarm was tried first and fails on Ocarina: the house loads past any warm-up guess, and load sites spend
the latch; r2/r3 below.) Function names come from dladdr, then the ELF .symtab of the running file (Linux/Android,
read once per site); elsewhere the `rlx+0x` offset for addr2line/atos.

Present boundary: `rl_frame_presented` (core/frame.c, every guest's own frame) ticks; the core presenter's tick
(present.c count_present) counts only for a guest that never ticks its own frame. Headless Switch never reaches the
presenter, so a presenter-only tick logged nothing (r1).

`RELIFT_VK_ACCT=1`: every 5 s, per present, the top sites per kind with created/destroyed/bytes, warm-up vs steady.

## (c) Per-thread per-present time split

API (core/include/relift/perf.h, built; no-ops when off or compiled out): `rl_perf_thread(name)` registers the calling
thread; `id = rl_perf_name("pump")` once; `rl_perf_phase_begin(id)/rl_perf_phase_end()`;
`rl_perf_wait_begin(RL_PERF_WAIT_GPU|THREAD|OTHER, reason)/rl_perf_wait_end()`. Nested; the innermost gets the time.
A registered thread's present-to-present wall splits exactly into busy by phase, waits by class and reason, idle, and
the tool's own clock reads, from 2 clock reads per transition into thread-owned counters. `RELIFT_PERF=1` logs
`perf <thread>: <ms>/present = busy .. (phase ms, ..); waits ..: gpu .., thread .., other .. (reason ms, ..); idle ..;
perf tool .. (<n> transitions/present)` every `RELIFT_PERF_WINDOW` presents. Ticked by the same frame boundary.

Left: moving NVN's frame attribution (game / GPU wait / display / render busy, per part) onto it. frame-attr
(dba1d935c) is not on main and touches nvn_vk.c, nvn_vkcalls.c, nvn_attr.c heavily; the move belongs on top of it once
it lands: nvn_attr_begin/mark/end become rl_perf_phase_begin/end, its GPU-wait and lock spans rl_perf_wait_begin with
reasons, and drain-why's reasons (3da426ad0) become wait reason names. NVN registers its render thread with
rl_perf_thread. No NVN call sites use rl_perf yet.

## (d) Exact, cheap, honest

No sampling: every wrapped call is counted. Off = the real gipa is returned (zero wrappers) and the present tick is one
branch. On: one hash insert/lookup under a mutex per create/destroy (steady state should have none). The tool times
its own bookkeeping per call and per tick with the monotonic clock and reports `vk accounting cost: X us/present over
N calls` with every report and alarm line.

## Tests (known answers; each fails with the code removed)

core/tests/test_vkacct.c, fake driver: a site making and freeing an image + 8 KiB memory every present, with a
0.15 ms allocation, is an alarm in every window from the first, at churn_site+0x.., 1.00/present, ranked above its
free image; a 20-present load of slow kept allocations alarms in its window only; a 500-buffer cheap burst is listed,
not alarmed; 1-in-20 churn is listed every window (0.05/present); counts are exact (111/111, per device's own
functions); a wrapper above (NVN memsites/vkcalls) names its caller; a guest frame takes the boundary over the
presenter; RELIFT_VK_CHURN=0 hands out the real loader; the cost line is present. With the wrap removed every vkacct
test fails; with the present tick removed 4 of 6 failed (checked before the rule change). test_perf.c: exact split on a
scripted clock, off counts nothing.

Builds: core_tests 9+2 pass on Linux; vkacct, perf, hostlib, present, frame and both tests compile -Werror for
windows-gnu, macos-arm64, android29 (NDK 27.3), x86_64-linux and iOS arm64 (ssh mac, xcrun iphoneos clang, with
RL_VULKAN_LINKED too), each with and without RL_NO_DEBUG_STUB; Wii U gx2_vk.o and GameCube gxvk.o compile.

## Results (Ocarina, Link's house, this PC's 3090, headless, 2026-12-08)

Correctness check, not timing (parent: 3090 at any load). Binary: reflink of lanes/frame-attr/m relinked with this
runtime (ninja in build/host, 4-6 steps, ~16 s CPU). r1: no vk lines (presenter-only tick; fixed). r2/r3: house windows
list image_of_desc correctly but the one-shot alarm was spent in the load. r5 (final rule), house from present 2623,
every window 4200-6899:

| window | alarm | made/present | destroyed/present | ms/present in vkAllocateMemory |
|---|---|---|---|---|
| 4200-4499 | vkAllocateMemory at image_of_desc+0xb3e | 0.56 | 0.56 | 0.282 |
| 5100-5399 | same | 0.80 | 0.80 | 0.448 |
| 6000-6299 | same | 0.84 | 0.84 | 0.498 |
| 6600-6899 | same | 0.84 | 0.84 | 0.422 |

Its vkCreateImage (image_of_desc+0x950) is listed below the alarm at the same rate (~0.01-0.02 ms/present). One
window (4800-5099) also alarms device_memory+0xaf at 0.19/present, 0.125 ms. Tool cost 136-152 us/present at ~824
wrapped calls/present (~0.17 us per wrapped call, measured). The alarm's ms is the allocation call only, not the 2.1
ms/present oot-alloc measured for the whole image churn (views, barriers, descriptor rewrites downstream).
