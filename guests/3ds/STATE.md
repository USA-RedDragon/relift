# Nintendo 3DS

relift reads decrypted 3DSX, NCCH/CXI (extended header, ExeFS, RomFS), SMDH and CRO files, finds the ARM11 code of a 3DSX or CXI ahead of time and lifts it to C (VFPv2 included); the kernel, services and GPU are not written yet, so the build stops after C and nothing runs.
