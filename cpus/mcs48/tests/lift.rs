//! The MCS-48 lifter: every template lifts to a block that verifies, the
//! undefined opcodes fail to lift, and a few instructions give the exit
//! the data book gives.

use relift_cpu_mcs48::{ENTRY, Entry, Group, Options, Ram, has_template, lift_bytes};
use relift_ir::{Flow, IoMap, Next};

fn opts() -> Options {
    Options::new(IoMap::memory())
}

const UNDEFINED: [u8; 26] = [
    0x01, 0x06, 0x0B, 0x22, 0x33, 0x38, 0x3B, 0x63, 0x66, 0x73, 0x82, 0x87, 0x8B, 0x9B, 0xA2, 0xA6,
    0xB7, 0xC0, 0xC1, 0xC2, 0xC3, 0xD6, 0xE0, 0xE1, 0xE2, 0xF3,
];

#[test]
fn every_template_lifts_and_verifies() {
    for ram in [Ram::B64, Ram::B128] {
        let mut o = opts();
        o.ram = ram;
        for code in 0..=255u8 {
            let r = lift_bytes(&[code, 0x5A], 0x123, &o);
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
        for e in [Entry::External, Entry::Timer] {
            let l = lift_bytes(&[], e.addr(), &o).unwrap();
            l.block.verify().unwrap();
            assert!(matches!(l.block.exit.next, Next::Const(0x003 | 0x007)));
        }
    }
}

#[test]
fn jumps_and_calls_name_their_targets() {
    let l = lift_bytes(&[0x24, 0x56], 0x100, &opts()).unwrap();
    assert_eq!(l.len, 2);
    assert!(matches!(l.block.exit.next, Next::Dynamic(_)));
    let l = lift_bytes(&[0x96, 0x40], 0x7FE, &opts()).unwrap();
    assert!(matches!(
        l.block.exit.next,
        Next::Select {
            taken: 0x740,
            not_taken: 0x000,
            ..
        }
    ));
    let l = lift_bytes(&[0x83], 0x200, &opts()).unwrap();
    assert!(matches!(l.block.exit.flow, Flow::Return));
    assert!(lift_bytes(&[], ENTRY + 2, &opts()).is_err());
}
