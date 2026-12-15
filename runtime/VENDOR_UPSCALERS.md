# Vulkan vendor upscalers

`picture.upscaler=xess` or `fsr4` replaces an in-frame upscaling call, not
window scaling. The runtime uses the game's colour, depth, motion vectors,
jitter, history reset, pre-exposure, optional exposure and mask. It records
on the same Vulkan device and command buffer, returning the inputs to
GENERAL layout. A frame without depth or motion uses FSR 1, like FSR 2's
spatial fallback. The game interface does not describe the camera or time
step; the AMD adapter uses the same camera and 60 Hz defaults as FSR 2.

Relift **does not ship or fetch either vendor's files**. Before startup,
place trusted, matching host libraries beside the executable, or point
`RELIFT_XESS_DIR` or `RELIFT_FSR4_DIR` at their containing directory. The
executable directory wins. Restart after changing files: the Vulkan device
must be created with the features the library asks for.

| Windows x64 Vulkan runtime | Requirements |
| --- | --- |
| Intel `libxess.dll` (XeSS-SR) | Intel Arc can use XMX with the appropriate driver. The cross-vendor implementation targets GPUs with DP4a or equivalent acceleration, including RTX 3090 and Radeon 780M class hardware. The library's Vulkan queries and context creation decide support, not the PCI vendor. |
| AMD `amd_fidelityfx_loader_vk.dll` **and** `amd_fidelityfx_upscaler_vk.dll` from the same signed SDK 2.4 distribution | FSR Upscaling 4.1.2 supports Radeon RX 9000 (RDNA 4, FP8), RX 7000 (RDNA 3, INT8), RX 6000 discrete and select Ryzen APUs. AMD lists AI Max 300/400, AI 9 300/400, AI Z2 Extreme, Z2 Extreme and Z2 A; do not infer 780M or Z1 Extreme support from RDNA alone. The driver must expose a 4.x provider. |

The hardware profile prefers DLSS, then a confirmed FSR 4 provider on
AMD, on tier 2 or higher. Next it selects XeSS on any GPU that accepted
the library's Vulkan requirements. For games that use the runtime's render
share, a selected DLSS, FSR 4 or XeSS stage with `picture.upscale_quality`
left at `game` uses Quality (two-thirds of each side) so that the game
produces an upscale pass. Other quality choices keep their specified share.

For FSR 4, Relift selects the returned provider ID and checks the created
context's provider too: a loader exposing only older effects is not FSR 4.
The adapter supports origin-aligned, base-level 2D images. XeSS negotiates
instance extensions, device extensions and the device feature chain before
creation. It uses the runtime's vector scales and inverse pre-exposure.

`rl_upscale_available` reports vendor readiness or a reason for the menu;
it does not start the GPU. `rl_upscale_effective` is `AUTO` until the first
successful in-frame record and then gives the actual stage, not the saved
preference. Library, provider, context or execution failure logs a reason
and selects built-in FSR 2. The log line `recorded xess` or `recorded fsr4`
means the SDK accepted a dispatch, not merely that a DLL loaded.

## Linux, Android and other hosts

A Windows DLL is not a native Linux or Android shared library. The public
[Intel SDK](https://github.com/intel/xess/tree/main/bin) has the Windows
implementation and public headers and samples, not source to build XeSS-SR
or an Android runtime. A [Proton proposal](https://github.com/ValveSoftware/Proton/pull/10289)
looks for a separate `libxess.so`; it does not implement XeSS. No public
native release was found in Intel's SDK. The [AMD SDK](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/tree/main/Kits/FidelityFX/signedbin)
ships Windows effects. Its [ML integration guide](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/main/Kits/FidelityFX/docs/techniques/super-resolution-ml.md)
requires signed binaries. The published FSR 2/3 code does not contain the
FSR 4 ML implementation, model data or a buildable set of ML shaders.
Relift does not extract them from a DLL. The native loader still accepts
user-supplied ABI-compatible `libxess.so`/`libxess.so.1` or `libfsr4.so`/
`libamd_fidelityfx_loader_vk.so`. Neither adapter has an Apple library candidate.

On Linux, `RELIFT_UPSCALER=xess RELIFT_XESS_DIR=/path/to/lib ./game` requests
XeSS before device creation. The adapter chooses the highest preset that fits
both render axes: AA (1×), Ultra Quality Plus (1.3×), Ultra Quality (1.5×),
Quality (1.7×), Balanced (2×), Performance (2.3×), Ultra Performance (3×).
Use `RELIFT_UPSCALER=fsr4 RELIFT_FSR4_DIR=/path/to/lib ./game` for the FFX
API. A provider may export `int reliftVkPrepareDevice(VkInstance,
VkPhysicalDevice, PFN_vkGetInstanceProcAddr, const void **chain,
const char **extension)` to check features, prepend persistent Vulkan feature
structures without modifying existing nodes and request an extension. Zero
means success. The driver must accept the resulting device and the provider
must return a 4.x version for the selected context, regardless of GPU brand.

Run `sh core/tests/vendor/check.sh` from `runtime/` after building `core_tests`
on Linux with Vulkan. The test builds disposable libraries and checks the call
order for successful and rejected requirements; it needs no vendor SDK.

## SDK references and terms

- [Intel XeSS-SR Vulkan API](https://github.com/intel/xess/blob/main/inc/xess/xess_vk.h)
  and [developer guide](https://github.com/intel/xess/blob/main/doc/xess_sr_developer_guide_english.md).
  The headers are MIT. The [Intel Simplified Software License](https://github.com/intel/xess/blob/main/LICENSE.txt)
  permits unmodified binary redistribution with notices and terms, prohibits
  endorsement without permission and disallows modification or reverse engineering.
- [AMD FSR SDK 2.4 release and hardware list](https://gpuopen.com/learn/amd-fsr-sdk-2-4-rx-6000-ryzen-apus/),
  [API and version queries](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/main/Kits/FidelityFX/docs/getting-started/ffx-api.md)
  and [license](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/main/Kits/FidelityFX/docs/license.md).
  The public API headers carry MIT terms. The separate binary license allows
  binary redistribution subject to notices/disclaimers and prohibits reverse
  engineering, decompilation and disassembly. The signed libraries are not
  covered by relift's MIT license.
