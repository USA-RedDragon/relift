# Windows M4: The Farmer Was Replaced (lane windows-m4, 2026-12-05)

Inventory [read from Jacob's Steam install, read only; copy in the lane
folder]. Run-time code: .work/design/guest-jit.md (Jacob 2026-12-05: Mono's
JIT stays as shipped; relift translates its output at run time).

## PE images (all PE32+ x86-64 unless noted)

| Image | Size | Imports |
|---|---|---|
| TheFarmerWasReplaced.exe | 672 KB | UnityPlayer.dll, KERNEL32 (Unity's stub launcher) |
| UnityPlayer.dll | 33.6 MB | KERNEL32, USER32, GDI32, d3d11, dxgi, OPENGL32, dwmapi, HID, IMM32, WINHTTP, WS2_32, bcrypt, CRYPT32, SETUPAPI, ole32, OLEAUT32, SHELL32, SHLWAPI, VERSION, WINMM, IPHLPAPI, api-ms-win-core-synch-l1-2-0, api-ms-win-core-winrt(-string) |
| MonoBleedingEdge/EmbedRuntime/mono-2.0-bdwgc.dll | 7.8 MB | KERNEL32, USER32, ADVAPI32, ole32, OLEAUT32, SHELL32, VERSION, WINMM, WS2_32, bcrypt; 1207 mono_* exports |
| MonoBleedingEdge/EmbedRuntime/MonoPosixHelper.dll | 609 KB | KERNEL32 |
| D3D12/D3D12Core.dll | 5.6 MB | api-ms-win-* sets, ntdll (Agility SDK; only loaded with -force-d3d12) |
| Plugins/x86_64/fmodstudio.dll | 3.3 MB | WS2_32, WINMM, KERNEL32, ADVAPI32, ole32 |
| Plugins/x86_64/resonanceaudio.dll | 817 KB | KERNEL32 |
| Plugins/x86_64/steam_api64.dll | 295 KB | KERNEL32, ADVAPI32, SHELL32 |
| Plugins/x86_64/lib_burst_generated.dll | 511 KB | none (Burst AOT output, native code) |
| Plugins/ARM64/fmodstudio.dll | 2.7 MB | (arm64, not loaded on x86-64) |
| UnityCrashHandler64.exe | 1.5 MB | separate process, not needed to run |

## Managed code and Mono

- Unity 6000.0.43f1 (97272b72f107), scripting backend Mono (not IL2CPP),
  boot.config `gfx-threading-mode=6`.
- 125 assemblies in TheFarmerWasReplaced_Data/Managed (31 MB): the game's
  Assembly-CSharp.dll (13 KB), Core.dll (592 KB), Utils.dll (332 KB),
  NewAssembly.dll, FMOD and Steamworks.NET bindings, Unity modules and the
  Mono 4.x class libraries (mscorlib 4.6 MB).
- Unity's Mono fork (Unity-Technologies/mono, bdwgc) includes the
  interpreter, the AOT loader and the JIT (strings `Interpreter: yes`,
  `--interpreter`, `--full-aot`, `mono_jit_set_aot_mode` exported).
  UnityPlayer binds 262 mono_* functions by GetProcAddress, among them
  mono_jit_parse_options and mono_jit_init_version; it does not bind
  mono_parse_env_options, so MONO_ENV_OPTIONS is likely ignored (to confirm
  by run). Not pursued: Jacob's direction keeps the JIT as shipped.
- Burst code is precompiled (lib_burst_generated.dll): lifted like any
  plugin, no run-time code.

## Graphics

UnityPlayer imports d3d11 and dxgi statically and OPENGL32; D3D12 is
loaded from D3D12/ on request. Default on Windows: D3D11 (Unity's default
graphics API list). `-force-d3d11`, `-force-d3d12`, `-force-glcore`
select others.

## Runs [measured]

- Wine 11.19, private prefix (lane folder), `-batchmode -nographics`,
  steam_appid.txt 2060160 in the lane copy: Unity initialises
  ("Initialize engine version: 6000.0.43f1"), Mono loads the Managed path,
  the null graphics device reports URP shaders unsupported; 715100 log lines
  in 90 s, no window. Gives a headless boot test for the lifted build.

## D3D11 path

windows-m4-plan.md section 4 option A: lift the game's modules, resolve
d3d11/dxgi on the system (Windows; Wine's wined3d or DXVK on Linux).
