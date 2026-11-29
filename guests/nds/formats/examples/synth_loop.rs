//! Writes a synthetic cartridge whose ARM9 counts r0 and stores it to 0x02200000 in a loop and whose ARM7 halts itself, for
//! scripts/ci/gdb-nds.sh: `cargo run -p relift-nds-formats --example synth_loop -- <out.nds>`.

use relift_nds_formats::checksum::crc16;
use relift_nds_formats::synth::{self, Spec, StaticSpec};

/// `mov r0, #0; mov r1, #0x02200000; loop: add r0, r0, #1; str r0, [r1]; b loop`.
const ARM9_LOOP: [u32; 5] = [
    0xE3A0_0000,
    0xE3A0_1622,
    0xE280_0001,
    0xE581_0000,
    0xEAFF_FFFC,
];
/// `mov r1, #0x04000000; add r1, r1, #0x300; mov r0, #0x80; strb r0, [r1, #1]; b .`: HALTCNT, then idle.
const ARM7_HALT: [u32; 5] = [
    0xE3A0_1301,
    0xE281_1C03,
    0xE3A0_0080,
    0xE5C1_0001,
    0xEAFF_FFFE,
];

fn patch(rom: &mut [u8], at: usize, words: &[u32]) {
    for (i, w) in words.iter().enumerate() {
        rom[at + 4 * i..at + 4 * i + 4].copy_from_slice(&w.to_le_bytes());
    }
}

fn main() {
    let out = std::env::args().nth(1).expect("an output path");
    let spec = Spec {
        title: "GDBNDS".to_owned(),
        arm9: StaticSpec {
            entry: 0x0200_0400,
            code_len: 0x600,
            ..StaticSpec::default()
        },
        arm7: StaticSpec {
            entry: 0x0238_0400,
            code_len: 0x600,
            ..Spec::default().arm7
        },
        ..Spec::default()
    };
    let mut rom = synth::rom(&spec);
    let word = |rom: &[u8], at: usize| {
        usize::try_from(u32::from_le_bytes([
            rom[at],
            rom[at + 1],
            rom[at + 2],
            rom[at + 3],
        ]))
        .expect("fits")
    };
    let arm9_off = word(&rom, 0x20);
    let arm7_off = word(&rom, 0x30);
    patch(&mut rom, arm9_off + 0x400, &ARM9_LOOP);
    patch(&mut rom, arm7_off + 0x400, &ARM7_HALT);
    let secure = crc16(&rom[arm9_off..0x8000]);
    rom[0x6C..0x6E].copy_from_slice(&secure.to_le_bytes());
    synth::fix_crcs(&mut rom);
    std::fs::write(out, rom).expect("the output is writable");
}
