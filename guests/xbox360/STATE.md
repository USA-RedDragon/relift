# Xbox 360

A decrypted XEX (no encryption, no or basic compression) loads at its image base with its sections, TLS, stack size and xboxkrnl.exe and xam.xex imports by ordinal; discovery from the entry, .pdata, the save and restore helpers and data words finds all its code, which is lifted on the Xenon profile (MSR[SF] = 0) to C. A clang-built ppc64 test program wrapped as a XEX runs on the minimal runtime/guests/xbox360 layer (DbgPrint only) and prints what qemu-ppc64 prints, with no instruction interpreted. No kernel HLE beyond DbgPrint, no GPU, audio, input or relift CLI entry yet.
