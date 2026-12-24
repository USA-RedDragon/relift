# Nintendo 3DS

relift reads decrypted 3DSX, NCCH/CXI (extended header, ExeFS, RomFS), SMDH and CRO files, finds the ARM11 code of a 3DSX or CXI ahead of time, lifts it to C (VFPv2 included) and links it with the runtime's kernel: threads, memory, synchronization objects, IPC and the srv port run a program headless, with its debug output; no service behind srv is written yet, so a libctru program stops at its first GetServiceHandle, and the GPU is not written yet.
