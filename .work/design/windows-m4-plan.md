# Windows guest milestone 4: what a real D3D11 game needs (lane windows-m3, 2026-12-05)

Claims marked [measured] come from this lane's runs; [read] from sources or
the win32md-check report; [plan] are proposals.

## 1. What M3 proved [measured]

- `corpus/d3d11.c` (device and swap chain, D3DCompile of vs_5_0 and ps_5_0
  through d3dcompiler_47, clear, one triangle, staging copy, Map, hash,
  Present) and `corpus/vulkan.c` (vulkan-1.dll through
  LoadLibrary and vkGetInstanceProcAddr, instance, device, render pass,
  pipeline from SPIR-V, readback) lift and run with output identical to
  native, 0 calls through the safety net.
- Same checksum (d3d11 2080298245, vulkan 1266603269) for native and lifted
  on: Wine 11.19 with wined3d (GL, RTX 3090); Wine with Proton 10.0's DXVK
  2.6.2 (private prefix, d3d11.dll and dxgi.dll native overrides, Vulkan on
  the 3090); the Windows 11 VM (D3D11 hardware path, which is the VM's basic
  adapter, and WARP forced with `-DFORCE_WARP`); Vulkan in the VM on Mesa
  lavapipe 26.3.1. The program is exact across rasterizers (flat colour,
  exact clear).
- No relift change was needed for COM beyond the missing runtime files
  (`cpus/x64/cpuid.c`, `core/ws_floor.c`): on an x86-64 host the guest calls
  vtable methods of system objects directly (same ABI, no conversion), and
  the 15 to 155 callbacks per run are the guest's own CRT and window
  procedure paths. Guest COM objects handed to the OS were not exercised
  (the sample has none).
- Cost: dev (-O0) images are 860 MB each (a 287 KB program); one lift is
  about 7 GB of cache. A game needs release builds and the shared lifted
  store; see section 5.

## 2. Cividle is not the D3D11 target [read]

The Steam install of Cividle is an Electron app (chrome pak files, libEGL,
libvk_swiftshader). Its only Windows PE is `steam_api64.dll`; the
win32md-check's "91 imports" are that DLL's. M4 with a D3D11 game needs
another title. Games scanned in `~/.cache/win32md-check` were: AI Learns To
Race, BloonsTD6, Lossless Scaling, The Farmer Was Replaced, wallpaper_engine,
Rocket League, Civ VI. Next step: re-run the scan listing d3d11, dxgi,
d3d12, d3dcompiler, vulkan-1, xinput, xaudio and dsound imports per game
and pick the smallest D3D11-only one (Unity D3D11 titles are the usual
shape: mono or il2cpp, so M5 overlaps).

## 3. What a real D3D11 game needs beyond the sample

| Area | Sample | Real game [read from the D3D11 API, plan] |
|---|---|---|
| COM interfaces | 6 (Device, DeviceContext, SwapChain, Texture2D, shaders, RTV), 24 distinct methods | ID3D11Device (43 methods) and DeviceContext (115) plus the 1 to 5 extension versions the game queries, about 25 resource and view interfaces (Buffer, Texture1D/2D/3D, SRV, UAV, RTV, DSV, sampler, blend, rasterizer and depth-stencil state, input layout, query, predicate, annotation), IDXGIFactory 1 to 5, Adapter, Output, SwapChain 1 to 4. About 400 methods in total, all called through vtables |
| QueryInterface | not used | constant: games QI for Device1..5, DXGIDevice, Debug. Works unchanged on x86-64 (the OS returns its own vtables) |
| Shaders | D3DCompile at run time | many games ship precompiled DXBC (no d3dcompiler); others call D3DCompile or D3DReflect from d3dcompiler_47 (4.6 MB, a system DLL, not lifted). Shader cache files are the game's own |
| Swap chain | DISCARD, windowed, 1 buffer, Present(0,0) | FLIP_DISCARD or FLIP_SEQUENTIAL with 2 to 3 buffers, Present(1,0) vsync, DXGI_PRESENT_ALLOW_TEARING, waitable swap chains (GetFrameLatencyWaitableObject), fullscreen transitions and ResizeBuffers, SetFullscreenState, GetContainingOutput, mode enumeration, HDR colour space calls. Present blocking relies on the OS compositor: under Wine on Linux this is wined3d or DXVK's presenter |
| Threading | one thread | deferred contexts, command lists, device context from several threads, fences (ID3D11Fence) |
| Callbacks into the guest | WNDPROC only | window procedures with raw input, WM_SIZE driven ResizeBuffers, timer and thread callbacks, debug message callbacks (ID3D11InfoQueue), user-supplied IUnknown objects (rare) |
| Related system DLLs | none | XInput, XAudio2 or WASAPI (COM, free-threaded), DirectInput, Steam API DLLs (game-shipped, lifted as own modules), Media Foundation or Bink for video |
| Debug | none | RenderDoc and PIX markers (ID3DUserDefinedAnnotation) must not break: the OS returns them |

Guest COM objects passed to the OS (IUnknown sinks, IMMNotificationClient,
IDXGIDebug callbacks): the vtable lives in non-executable guest pages, so
the OS's call faults into the safety net on x86-64. The thunk generator
marks callback parameters by delegate type only; COM interface parameters
with guest implementations need the winmd interface table (section 6).

## 4. Two ways to run a game's D3D11

### A. Lift the game, call the system's D3D11 (what M3 does) [measured]

The game's d3d11.dll and dxgi.dll imports resolve to whatever is installed:
on Windows the real ones; under Wine on Linux wined3d or a DXVK override
the user installs, as with any Windows program. relift ships no D3D code.

- Exact: the system library is the reference; M3 shows it unchanged on
  three implementations.
- Speed: guest to system calls are a register move (x86-64 host). The cost
  is the stack the user already has: wined3d GL (slow on D3D11-heavy
  titles, no tessellation or compute on weaker GL) or DXVK on Vulkan. Under
  Wine on Linux the game is a Windows process, so relift adds nothing to
  the graphics path; it only adds lifted-code speed versus the original.
- Licence: nothing of Wine, DXVK or Mesa is in relift.
- Needs: nothing new in the thunk generator; COM method signatures only
  for the arm64 host (section 3.2 of windows-guest.md) and for guest
  objects handed to the OS.
- Limits: macOS (no Wine on Apple Silicon by default; Wine via
  Crossover/GPTK is a user install) and Android have no D3D11 provider to
  lean on. Windows ARM is native.

### B. Forward D3D11 at API level to DXVK built as a host library (Jacob's question) [plan]

Guest d3d11 and dxgi calls are thunked into a DXVK compiled by us for the
host (the zlib-licensed code, with its WSI layer), the way relift forwards
GL on other guests. Correction to the question: Proton does not use a Linux
native DXVK. Proton and Wine run DXVK's Windows PE d3d11.dll and dxgi.dll
over winevulkan. "dxvk-native" is a separate, smaller community-maintained
build that makes d3d9, d3d11 and dxgi Linux shared libraries over SDL or
GLFW windows, using stub Windows headers and a native COM shim; it exists
for ports and tools, lags DXVK master, and is not exercised by games at
scale [read, not tested here].

- Exactness: DXVK's own behaviour, the same code as the Wine path, so
  rendering is equal to what DXVK users see; and divergences from real
  Windows D3D11 (wined3d and DXVK both differ from the Windows driver in
  corner cases) are the same either way. The thunk layer adds a risk
  wined3d and DXVK do not have: the forwarding of every COM method and
  struct, where a signature mistake corrupts silently (the winmd has the
  signatures, but D3D11's COM interface types are in Windows.Win32.winmd
  for Direct3D11 and Dxgi; D3D12 is the known gap).
- Speed: removes Wine, the Win32 window and message layers, and
  winevulkan's marshalling from the graphics path on Linux, macOS (over
  MoltenVK, DXVK's Metal-less route with extra extension gaps) and
  Android (Vulkan drivers vary: DXVK needs features such as geometry
  shaders and transform feedback that Adreno and Mali drivers often lack,
  the same limits Winlator and others hit). The cost is a thunk per call
  plus guest to host object wrapping: the same cost as option A on x86-64.
  No measured number exists; the first experiment is the sample under both
  and a frame loop with many small draws.
- Licence: DXVK is zlib: usable, attribution in docs. DXVK-native pulls
  SDL (zlib), Vulkan headers (Apache-2.0 or MIT), SPIRV-Headers (MIT). No
  GPL. Wine's wined3d is LGPL-2.1: linking or lifting from it is out of
  the question, only its behaviour may inform.
- Thunk generator needs: (1) COM vtable thunks per interface from the winmd
  (method order, parameter types, out parameters with an IID, which
  decides the proxy type for QueryInterface); (2) object identity: one
  host object, one guest wrapper, stable across QI and Release; (3) struct
  layout conversion only where pointers or HANDLEs inside are host
  objects (windows: HWND must map to a host window, which on Linux means
  our own window layer, a major part of the cost: Wine provides it today);
  (4) reverse thunks for guest-implemented interfaces.
- Missing without Wine: HWND, message loop, DXGI output and mode listing,
  fullscreen and HDR calls, d3dcompiler (Microsoft's, closed: needs
  vkd3d-shader's DXBC compiler or the game's precompiled DXBC; vkd3d is
  LGPL-2.1 and its shader compiler is not a drop-in D3DCompile),
  XInput/XAudio/DirectInput. This is why B is a larger project than the
  D3D11 calls themselves.

### C. Lift wined3d (the question's second option) [plan, rejected]

Wine's wined3d.dll is LGPL-2.1 and itself a Windows DLL. Lifting it as a
guest module and shipping the result makes a derivative that must carry the
LGPL's relinking terms; it also gains nothing over A, which already runs
the real wined3d under Wine. Rejected for licence and no benefit.

### Recommendation

M4 uses A: lift the game's own modules, resolve D3D11 on the system. Under
Wine on Linux the user's stack (wined3d, or DXVK as installed by
Proton/Lutris) is the provider; document `WINEDLLOVERRIDES=d3d11,dxgi=n`
with DXVK for speed. Prototype B as a spike after M4 on one question: does
DXVK-native, called through generated COM thunks from the lifted sample,
give the same checksum and a lower per-frame cost than Wine+DXVK. Build
the winmd COM table in the thunk generator first (needed for the arm64 host
anyway), so the spike costs little.

## 5. Work list for M4 [plan]

1. Pick a D3D11-only game (section 2); list its imports and COM interfaces
   by running the lifted game with a trace of QueryInterface IIDs.
2. Release builds: 860 MB dev images do not scale; confirm -O2 image size and
   the shared lifted store for the game's modules.
3. Safety net count must be 0 for the game's D3D11 start; every non-zero
   hit names the import that passed a guest address: add it to
   `callbacks.txt` (typed) or the generator.
4. Swap chain variants: FLIP model and waitable object in the corpus
   (extend `d3d11.c` with a second program, `d3d11flip.c`, hashing a
   readback after 3 Presents).
5. Guest COM object test: a program passing its own IDXGIDebug-like sink
   or IMMNotificationClient to the OS, to exercise the typed reverse thunk
   path for COM.
6. D3DCompile versus precompiled DXBC, D3DReflect, shader cache on disk.
7. XInput, XAudio2 or WASAPI smoke program on the same pattern.
8. Run under Wine+DXVK and the VM with the checksum table
   (`tab/TABLE.txt` shape) as the acceptance test.

## 6. Thunk generator work for B or arm64 [plan]

Read the winmd interface types (Direct3D11, Dxgi, Direct3D) and emit per
interface: vtable slot order, method signatures, and for each out parameter
the riid pairing. Emit proxy classes for guest-to-host and host-to-guest.
The generator today emits callback tables only (`callbacks.txt` and
`gen/win32-callbacks.txt`); COM is the next table.
