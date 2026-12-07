# GameCube and Wii

A GameCube DOL is lifted over the PowerPC lifter and run on a GameCube machine with the GX pipeline (CPU front end, Vulkan renderer, EFB in the fragment program): libogc's hello and thread programs and a supervisor test DOL match Dolphin, and a GX conformance sweep and the devkitPro GX examples are compared with Dolphin's software renderer frame by frame. EFB copies do not yet write main memory, the DSP and audio are not modelled, and nothing of the Wii (Hollywood, IOS) exists yet.
