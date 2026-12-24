# relift-3ds-formats

Readers for decrypted Nintendo 3DS files: 3DSX with its relocating loader, NCCH/CXI with the extended header, ExeFS (reverse-LZ `.code`) and RomFS (IVFC level 3), SMDH and CRO. Encrypted NCCH dumps are refused with an error that asks for a decrypted dump; nothing is decrypted.

Why own code: the permissively licensed RomFS reader found (fs3ds, CC0) is RomFS-only, dates from 2020 and is tied to a virtual file system trait; the other 3DS container crates are under non-permissive licenses. The layouts follow 3dbrew's format pages, and every test builds its input with `synth`.

`cargo run -p relift-3ds-formats --example inspect -- <file>` prints what is in a file.
