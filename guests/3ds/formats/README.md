# relift-3ds-formats

Readers for decrypted Nintendo 3DS files: 3DSX with its relocating loader, NCCH/CXI with the extended header, ExeFS (reverse-LZ `.code`) and RomFS (IVFC level 3), SMDH and CRO. Encrypted NCCH dumps are refused with an error that asks for a decrypted dump; nothing is decrypted.

Why own code: the permissively licensed RomFS reader found (fs3ds, CC0) is RomFS-only, dates from 2020 and is tied to a virtual file system trait; the other 3DS container crates are under non-permissive licenses. The layouts follow 3dbrew's format pages, and every test builds its input with `synth`.

`cargo run -p relift-3ds-formats --example inspect -- <file>` prints what is in a file.

`bcfnt` reads and writes BCFNT fonts (CFNT, FINF, TGLP, CWDH, CMAP; 3dbrew's BCFNT page and libctru's `font.h`). `sysfont` builds relift's own 3DS system font from `sysfont/glyphs.txt`, glyphs drawn for relift (MIT, see `sysfont/NOTICE`; never the console's font). The runtime serves it through APT GetSharedFont from the generated `runtime/guests/3ds/sysfont.c`: after editing the glyphs run `cargo run -p relift-3ds-formats --example sysfont > runtime/guests/3ds/sysfont.c`; the `bcfnt` test fails while the C file is stale. `--example sysfont -- --bcfnt > <file>` writes the BCFNT itself. `shared_font` reads a shared font the user dumped from their own console (`game.font`): the shared memory block, a CFNT or relocated CFNU, each optionally LZ10/LZ11 compressed; it validates the font and returns it with its pointers as file offsets for the runtime to relocate. Its tests build every form from relift's own fonts (`synth::shared_font_block`, `synth::lz_literal`); no console font is in the repository.
