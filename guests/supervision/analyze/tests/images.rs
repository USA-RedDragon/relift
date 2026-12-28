//! Exact discovery bounds from the synthetic CLI and emitter images.
mod order;
#[path = "support/programs.rs"]
mod programs;
#[path = "support/units.rs"]
mod units;
use order::analyze;
use relift_supervision_analyze::{Config, FIXED_SOURCE, Image, Loc, Miss};
use std::collections::{BTreeMap, BTreeSet};
fn fixed(addr: u16) -> Loc {
    Loc {
        src: FIXED_SOURCE,
        addr,
    }
}
fn check(
    img: Image,
    runs: &[(u32, u16, &[u8])],
    returns: &[u16],
    misses: &[(u16, u16)],
    fanout: bool,
) {
    let r = analyze(&img, &[], Config::default());
    assert!(!r.truncated);
    let mut code = BTreeMap::new();
    let mut banks = BTreeSet::new();
    for &(src, start, lens) in runs {
        if src != FIXED_SOURCE {
            banks.insert(src);
        }
        let mut addr = start;
        for &n in lens {
            let bytes = img.window(addr, Some(src as u8));
            code.insert(Loc { src, addr }, bytes[..usize::from(n)].to_vec());
            addr += u16::from(n);
        }
    }
    assert_eq!(r.code, code);
    assert_eq!(r.banks, banks);
    assert_eq!(r.returns, returns.iter().copied().map(fixed).collect());
    assert_eq!(
        r.all_banks,
        if fanout {
            BTreeSet::from([0x8000])
        } else {
            BTreeSet::new()
        }
    );
    assert_eq!(
        r.unresolved,
        misses
            .iter()
            .map(|&(at, target)| (fixed(at), BTreeSet::from([Miss::NoCode(target)])))
            .collect()
    );
}

#[test]
fn indexed_video_stores_keep_the_selected_bank() {
    check(
        Image::new(&programs::program()),
        &[
            (0, 0x8000, &[2, 3, 1]),
            (2, 0x8000, &[2, 3, 1]),
            (
                FIXED_SOURCE,
                0xc000,
                &[1, 2, 1, 1, 2, 3, 2, 1, 3, 3, 1, 2, 3, 2, 3, 3, 3, 3, 3],
            ),
            (FIXED_SOURCE, 0xc100, &[1]),
        ],
        &[0xc019, 0xc021],
        &[],
        false,
    );
}

#[test]
fn unknown_bank_fans_out_at_the_call() {
    check(
        Image::new(&programs::every_bank()),
        &[
            (0, 0x8000, &[1, 1]),
            (1, 0x8000, &[1, 1]),
            (2, 0x8000, &[1, 1]),
            (3, 0x8000, &[1, 1]),
            (FIXED_SOURCE, 0xc100, &[1]),
            (FIXED_SOURCE, 0xc200, &[1, 2, 1, 1, 2, 2, 2, 3, 3, 3]),
        ],
        &[0xc211],
        &[],
        true,
    );
}

#[test]
fn ram_jump_remains_open() {
    check(
        Image::new(&programs::stray()),
        &[
            (FIXED_SOURCE, 0xc000, &[1, 2, 1, 3]),
            (FIXED_SOURCE, 0xc100, &[1]),
        ],
        &[],
        &[(0xc004, 0x200)],
        false,
    );
}

#[test]
fn irq_and_main_keep_their_distinct_misses() {
    check(
        Image::new(&programs::cli_irq()),
        &[
            (
                FIXED_SOURCE,
                0xc000,
                &[
                    1, 2, 1, 1, 2, 2, 2, 2, 3, 2, 3, 2, 2, 1, 2, 1, 2, 1, 2, 2, 2, 2, 2, 1, 2, 3, 3,
                ],
            ),
            (FIXED_SOURCE, 0xc100, &[3, 2, 3, 2, 2, 2, 3, 2, 1]),
        ],
        &[],
        &[(0xc02d, 0x300), (0xc10e, 0x300)],
        false,
    );
}

#[test]
fn lift_image_reaches_only_the_selected_bank() {
    check(
        units::image(),
        &[
            (0, 0x8000, &[2, 1]),
            (FIXED_SOURCE, 0xc000, &[2, 1, 2, 3, 3, 3]),
            (FIXED_SOURCE, 0xff00, &[1]),
        ],
        &[0xc00b],
        &[],
        false,
    );
}

#[test]
fn identical_banks_retain_distinct_sources() {
    check(
        units::shared(),
        &[
            (0, 0x8000, &[1]),
            (1, 0x8000, &[1]),
            (2, 0x8000, &[1, 1]),
            (3, 0x8000, &[1]),
            (FIXED_SOURCE, 0xe000, &[2, 1, 2, 3, 3, 3]),
            (FIXED_SOURCE, 0xff00, &[1]),
        ],
        &[0xe00b],
        &[],
        true,
    );
}
