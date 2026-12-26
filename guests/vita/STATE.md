# PlayStation Vita

Decrypted PS Vita modules (a SELF around a decrypted ELF, an ELF or an app tree) are read, their ARM and Thumb-2 code is found and lifted, and `relift import`, `build` and `run` run one headless on the runtime Vita layer: the user memory map, module_start on the main thread, threads on one run token, semaphores, mutexes, lightweight mutexes, event flags, memory blocks, sceClibPrintf and sceKernelExitProcess; any other import stops with a report naming it, and graphics, audio, input, files and saves do not exist yet.
