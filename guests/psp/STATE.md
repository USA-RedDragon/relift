# PlayStation Portable

Decrypted EBOOT.PBP (its DATA.PSP), PARAM.SFO, ELF, PRX and UMD files are read, and one PRX or ELF module is lifted ahead of time over the Allegrex profile and run on the host on an HLE kernel: threads with priority scheduling, semaphores, event flags, mutexes and lightweight mutexes, callbacks, user memory blocks, a deterministic clock, and files on host directories mounted as ms0:, umd0:, disc0: and host0:; no message pipes, mailboxes, FPL/VPL, alarms, VTimers, interrupts, display, input, graphics or audio yet.
