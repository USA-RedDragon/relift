# System font source

`glyphs.txt` holds original 5x7 glyph shapes for ASCII 0x20 to 0x7E, drawn for
relift. They are not taken from any console's BIOS, from another emulator or
from a third-party font, so the data is under the project's MIT license and
needs no separate notice.

`gen.py glyphs.txt ../../runtime/guests/ngp/run/sysfont.c` writes the C table
(each glyph is placed one pixel from the cell's left edge; bit 7 is the cell's
leftmost pixel). `--check` as a third argument compares instead of writing.
