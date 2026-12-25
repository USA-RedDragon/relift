//! Every opcode lifts, with the length and the fetched bytes of the
//! SPC700's instruction table; the one-byte instructions and DBNZ Y read
//! the byte after the opcode once as a dummy cycle, and no other
//! instruction does.

use relift_cpu_spc700::{Options, lift_bytes};
use relift_ir::{AddrClass, IoMap};

/// The instruction lengths, one row of 16 opcodes per high nibble.
const LENGTHS: [&str; 16] = [
    "1123231223323131",
    "2123233231221133",
    "1123231223323132",
    "2123233231221123",
    "1123231223323132",
    "2123233231221133",
    "1123231223323131",
    "2123233231221121",
    "1123231223323213",
    "2123233231221111",
    "1123231223323211",
    "2123233231221111",
    "1123231223323211",
    "2123233222221131",
    "1123231223323111",
    "2123233222321121",
];

fn opts() -> Options {
    Options::new(IoMap {
        ranges: Vec::new(),
        default: AddrClass::Device,
    })
}

#[test]
fn every_opcode_lifts_with_its_length() {
    for op in 0..=255u8 {
        let want = u16::from(LENGTHS[usize::from(op >> 4)].as_bytes()[usize::from(op & 15)] - b'0');
        let l = lift_bytes(&[op, 0x12, 0x34, 0x56], 0x1234, &opts())
            .unwrap_or_else(|e| panic!("{op:02x}: {e}"));
        assert_eq!(l.len, want, "{op:02x}: length");
        let offs: Vec<u16> = l.fetches.iter().map(|f| f.0).collect();
        assert_eq!(offs, (0..want).collect::<Vec<_>>(), "{op:02x}: fetches");
        let dummies: Vec<u16> = l.dummies.iter().map(|d| d.0).collect();
        let want_dummies: &[u16] = if want == 1 || op == 0xFE { &[1] } else { &[] };
        assert_eq!(dummies, want_dummies, "{op:02x}: dummy reads");
    }
}

#[test]
fn short_bytes_fail() {
    assert!(lift_bytes(&[0x5F, 0x00], 0, &opts()).is_err());
    assert!(lift_bytes(&[], 0, &opts()).is_err());
}

#[test]
fn addresses_above_16_bits_fail() {
    assert!(lift_bytes(&[0x00], 0x1_0000, &opts()).is_err());
}
