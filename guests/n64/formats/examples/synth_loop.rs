//! Writes a synthetic cartridge whose boot code counts t1 and stores it to 0x80100000 in a loop, for
//! scripts/ci/gdb-n64.sh: `cargo run -p relift-n64-formats --example synth_loop -- <out.z64>`.

use relift_n64_formats::cic::Cic;
use relift_n64_formats::synth::{self, Spec};

/// `lui t0, 0x8010; li t1, 0; loop: addiu t1, t1, 1; sw t1, 0(t0); b loop; nop`.
const LOOP: [u32; 6] = [
    0x3C08_8010,
    0x2409_0000,
    0x2529_0001,
    0xAD09_0000,
    0x1000_FFFD,
    0x0000_0000,
];

fn main() {
    let out = std::env::args().nth(1).expect("an output path");
    let mut rom = synth::rom(&Spec {
        crc_as: Some(Cic::C6102),
        ..Spec::default()
    });
    // The boot code at 0x1000 runs from 0x80000400.
    for (i, w) in LOOP.iter().enumerate() {
        rom[0x1000 + 4 * i..0x1004 + 4 * i].copy_from_slice(&w.to_be_bytes());
    }
    let (c1, c2) = relift_n64_formats::checksum::compute(&rom, Cic::C6102).expect("a checksum");
    rom[0x10..0x14].copy_from_slice(&c1.to_be_bytes());
    rom[0x14..0x18].copy_from_slice(&c2.to_be_bytes());
    std::fs::write(out, rom).expect("the output is writable");
}
