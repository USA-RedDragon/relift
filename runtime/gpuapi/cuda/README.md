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
