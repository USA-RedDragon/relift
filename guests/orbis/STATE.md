# PlayStation 4

Decrypted Sony ELF executables and modules are read with their Sony segments, module and library tables, NID imports and exports, relocations and process parameter, plus the PS4 param.sfo and the PS5 param.json; PS4 and PS5 fake SELF files (segments in the clear) are unwrapped and encrypted SELF containers refused. Discovery finds an ELF's code ahead of time over the x86-64 frontend for the PS4's AMD Jaguar, with relocations applied and system library calls resolved by NID through the PLT, and emits it as C. No runtime, GPU, audio or input yet, and nothing runs.
