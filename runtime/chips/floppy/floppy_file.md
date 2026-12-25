# RLFLOPPY: the runtime's floppy disk file

The import step writes every guest floppy image (DMK, JV1, JV3, EDSK, MGT, SAD, ST, MSA, STX, D88 and the rest) as one RLFLOPPY file with core/diskimg's `tracks` module; `rl_floppy_image_load` (floppy.h) reads it and `rl_floppy_image_save` writes it back after the guest writes to the disk. core/diskimg decodes the saved file back into sectors for write-back to the original format.

All numbers are little-endian. Offsets are from the start of the file.

| Offset | Size | Field |
|---|---|---|
| 0 | 8 | `RLFLOPPY` |
| 8 | 4 | version, 1 |
| 12 | 2 | cylinders, at most 86 |
| 14 | 1 | heads, 1 or 2 |
| 15 | 1 | form: 0 3.5", 1 5.25", 2 8", 3 3" |
| 16 | 4 | flags: bit 0 write protected |
| 20 | 4 | track table offset |
| 24 | 2 | rpm the media was written at (300 or 360) |
| 26 | 6 | reserved, 0 |

The track table has `cylinders * heads` entries of 32 bytes, head fastest:

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | kind: 0 unformatted (no flux), 1 cells, 2 sectors |
| 1 | 1 | sectors: encoding, 0 FM, 1 MFM |
| 2 | 2 | sectors: count; 0 is a formatted blank track (gaps only, no ID mark) |
| 4 | 4 | sectors: cell length in rotation units (a revolution is 200,000,000): 4000 FM DD, 2000 MFM DD, 1000 MFM HD at 300 rpm, 1200 for 2HD at 360 rpm |
| 8 | 4 | cells: offset of the cell array; sectors: offset of the sector table |
| 12 | 4 | cells: cell count; sectors: offset of the raw Read Track bytes, or 0 |
| 16 | 4 | cells: write splice position; sectors: raw length |
| 20 | 4 | sectors: raw offset of the first sync |
| 24 | 2 | sectors: gap 4a, gap 1 (one byte each) |
| 26 | 2 | sectors: gap 2, gap 3 (one byte each) |
| 28 | 1 | sectors: gap filler byte |
| 29 | 3 | reserved, 0 |

Cells are `u32`: position in the revolution (0 to 199,999,999) in bits 0-27, kind in bits 28-31 (0 flux transition, 1 start of an unmagnetized zone, 2 start of a damaged zone, 3 end of a zone), sorted by position.

A sector table entry is 28 bytes, in order around the track:

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | ID field C, H, R, N as recorded (may differ from the physical track, may repeat) |
| 4 | 1 | flags: bit 0 ID CRC error, 1 data CRC error, 2 deleted data mark, 3 no data mark, 4 no ID mark, 5 FM sector on an MFM track |
| 5 | 1 | copies of the data (weak sectors keep several, one read per revolution in turn) |
| 6 | 2 | read time in 1/16384 of nominal byte time, 0 for nominal |
| 8 | 4 | position of the ID mark from the index in data bits, or -1 to lay out with the gaps |
| 12 | 4 | stored data length per copy (may differ from 128 << N) |
| 16 | 4 | offset of the data, `copies * length` bytes |
| 20 | 4 | offset of the fuzzy mask (`length` bytes, set bits read random each revolution), or 0 |
| 24 | 1 | EDSK ST1 as recorded (write-back only) |
| 25 | 1 | EDSK ST2 as recorded (write-back only) |
| 26 | 2 | reserved, 0 |

Rendering: with raw Read Track bytes the cells come from them and the sectors' data, fuzzy bits and timing are laid over them; without, sectors are laid out with the gaps, gaps shrinking to their minimum and then the track's cell length shrinking when the sectors overflow the track. A data field past the index is cut there.
