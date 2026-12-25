//! Synthetic inputs for tests: hand-assembled 68000 words in GEMDOS
//! executables and volumes built with `relift_atarist_formats::synth`.
//! Never program data.

use relift_atarist_formats::Geometry;
use relift_atarist_formats::synth::{floppy, make_bootable, program};

/// The big-endian bytes of `words`.
#[must_use]
pub fn bytes(words: &[u16]) -> Vec<u8> {
    words.iter().flat_map(|w| w.to_be_bytes()).collect()
}

/// The two words of a long.
#[must_use]
pub fn hl(v: u32) -> [u16; 2] {
    [(v >> 16) as u16, v as u16]
}

/// A GEMDOS executable whose text is `words`, with `data` bytes and
/// fixups at `relocs` (offsets into text and data).
#[must_use]
pub fn prg(words: &[u16], data: &[u8], relocs: &[u32]) -> Vec<u8> {
    program(&bytes(words), data, 0, relocs)
}

/// A double-sided floppy with `files` and, when `boot` is given, an
/// executable boot sector whose code (after the parameter block) is
/// `boot`.
#[must_use]
pub fn volume(boot: Option<&[u16]>, files: &[(&str, &[u8])]) -> Vec<u8> {
    let mut raw = floppy(
        Geometry {
            tracks: 80,
            sides: 2,
            sectors: 9,
        },
        files,
    );
    if let Some(w) = boot {
        make_bootable(&mut raw, &bytes(w));
    }
    raw
}
