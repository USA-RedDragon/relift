use std::collections::BTreeSet;

use relift_sms_analyze::{CodeSrc, Config, analyze};
use relift_sms_formats::MapperKind;

fn check(name: &str, parts: &[(usize, &[u8])], expected: &[u16]) {
    let mut image = vec![0xFF; 0x8000];
    for (at, bytes) in parts {
        image[*at..*at + bytes.len()].copy_from_slice(bytes);
    }
    let report = analyze(&image, Config::new(MapperKind::None, false));
    assert!(!report.stats.truncated);
    let expected: BTreeSet<_> = expected
        .iter()
        .map(|&at| (at, CodeSrc::Rom { bank: 0 }))
        .collect();
    let actual: BTreeSet<_> = report
        .instructions
        .keys()
        .map(|loc| (loc.addr, loc.src.clone()))
        .collect();
    let found = expected.intersection(&actual).count();
    let missed: Vec<_> = expected.difference(&actual).collect();
    let wrong: Vec<_> = actual.difference(&expected).collect();
    println!(
        "{name}: found={found} missed={} wrong={}",
        missed.len(),
        wrong.len()
    );
    assert!(
        missed.is_empty() && wrong.is_empty(),
        "{name}: missed={missed:?} wrong={wrong:?}"
    );
}

#[test]
fn computed_jump_does_not_discover_fallthrough() {
    check(
        "computed-jump",
        &[
            (0, &[0xF3, 0x21, 0x10, 0, 0xE9, 0xC9]),
            (0x10, &[0x18, 0xFE]),
        ],
        &[0, 1, 4, 0x10],
    );
}

#[test]
fn exchanged_return_address_reaches_only_its_replacement() {
    check(
        "replaced-return",
        &[
            (0, &[0xF3, 0x31, 0xF0, 0xDF, 0xCD, 0, 1, 0x76]),
            (0x100, &[0x21, 0, 2, 0xE3, 0xC9]),
            (0x200, &[0x18, 0xFE]),
        ],
        &[0, 1, 4, 0x100, 0x103, 0x104, 0x200],
    );
}
