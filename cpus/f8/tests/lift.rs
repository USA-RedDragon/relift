//! The F8 lifter: every template lifts to a block that verifies, the
//! undefined opcodes fail to lift, and a few instructions give the exit
//! the data sheet gives.

use relift_cpu_f8::{ENTRY, Entry, Group, Options, has_template, lift_bytes, privileged};
use relift_ir::{Flow, IoMap, Next};

fn opts() -> Options {
    Options::new(IoMap::memory())
}

const UNDEFINED: [u8; 14] = [
    0x2D, 0x2E, 0x2F, 0x3F, 0x4F, 0x5F, 0xA2, 0xA3, 0xB2, 0xB3, 0xCF, 0xDF, 0xEF, 0xFF,
];

#[test]
fn every_template_lifts_and_verifies() {
    let o = opts();
    for code in 0..=255u8 {
        let r = lift_bytes(&[code, 0x5A, 0xA5], 0x1234, &o);
        if UNDEFINED.contains(&code) {
            assert!(!has_template(Group::Base, code), "{code:02x}");
            assert!(r.is_err(), "{code:02x} lifts");
            continue;
        }
        let l = r.unwrap_or_else(|e| panic!("{code:02x}: {e}"));
        l.block
            .verify()
            .unwrap_or_else(|e| panic!("{code:02x}: {e:?}"));
    }
    let l = lift_bytes(&[], Entry::Interrupt.addr(), &o).unwrap();
    l.block.verify().unwrap();
    assert!(matches!(l.block.exit.next, Next::Dynamic(_)));
}

#[test]
fn jumps_and_calls_name_their_targets() {
    let l = lift_bytes(&[0x29, 0x12, 0x34], 0x100, &opts()).unwrap();
    assert_eq!(l.len, 3);
    assert!(matches!(l.block.exit.next, Next::Const(0x1234)));
    let l = lift_bytes(&[0x28, 0x08, 0x00], 0x100, &opts()).unwrap();
    assert!(matches!(l.block.exit.flow, Flow::Call { ret: 0x103 }));
    let l = lift_bytes(&[0x84, 0xFE], 0x200, &opts()).unwrap();
    assert!(matches!(
        l.block.exit.next,
        Next::Select {
            taken: 0x1FF,
            not_taken: 0x202,
            ..
        }
    ));
    let l = lift_bytes(&[0x1C], 0x200, &opts()).unwrap();
    assert!(matches!(l.block.exit.flow, Flow::Return));
    assert!(lift_bytes(&[], ENTRY + 1, &opts()).is_err());
    assert!(privileged(0x29) && privileged(0xB4) && !privileged(0xB1));
}
