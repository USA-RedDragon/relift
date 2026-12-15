# AOT CUDA launches in a Vulkan command buffer

An embedded library can issue CUDA work directly on a Vulkan command buffer.
This is the packed launch subset of `VK_NVX_binary_import`, not a system
`libcuda` replacement. Never install a driver or advertise an extension.

The build translates a module and records its digest, exported names, launch
ABI and static shared memory alongside the SPIR-V. At load, select the exact
module and export. At launch, validate grid, block, shared bytes and argument
length, then snapshot the packed argument bytes behind the compute header in
constant bank zero. The provider owns pointer relocations, descriptors and
resource lifetimes. Match the compute pipeline's specialization to its launch.
Reject unknown functions and unsupported launch forms before recording.

Use the caller's command buffer: no auxiliary queue, CUDA context, external
memory handle, semaphore, submit or implicit wait. The caller keeps all GPU
objects and unique parameter storage alive until retirement and inserts the
barriers implied by its graph. A library using independent streams or a
separate CUDA driver entry point needs another adapter.

Use one `rl_cu_registry` per device and serialize creation, destruction and
lookup. NVX handles are integers scoped to that registry, not host addresses.
Destroy functions before their module. Destroying a live parent, reusing a
stale token or mixing handle types is an error. The provider owns the module
and kernel metadata until all dependent work has retired.

`rl_cu_load` matches the input SHA-256 and `rl_cu_find` selects a named
function. `rl_cu_record` accepts a pre-specialized pipeline, bound resource
sets and a host-coherent mapping of their constant bank. Validate the host
device's dispatch limits and map all guest pointers before calling. This
adapter expects one extras list (pointer tag 1, size tag 2, terminator),
not five separate lists. `rl_cu_pack` also works without a Vulkan device.

Run `sh runtime/gpuapi/cuda/tests/check.sh "$PWD/out"` for the CPU checks.
`sh runtime/gpuapi/cuda/tests/build-gpu.sh "$PWD/out"` builds the AMD-only
Vulkan test `out/gpu` from an owned GLSL input. This tests the calling
convention and dispatch, not a CUDA compiler or a vendor model.
