# PlayStation Vita

Decrypted PS Vita modules (a SELF around a decrypted ELF, an ELF or an app tree) are read, their ARM and Thumb-2 code is found and lifted, and `relift import`, `build` and `run` run one headless on the runtime Vita layer: the user memory map, module_start on the main thread, threads on one run token, semaphores, mutexes, lightweight mutexes, event flags, memory blocks, sceClibPrintf and sceKernelExitProcess; unsupported imports stop with a report. Terminal I/O is present, not a complete filesystem or graphics stack.
