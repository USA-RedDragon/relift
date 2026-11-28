//! A carved program (SPH and code, no code header) as the translator's
//! input: what the table crate reads from a Switch 1 game's program folder.

use relift_gpu_nv::program::Stage;
use relift_gpu_sm53::lower::carved_program;
use relift_gpu_sm53::program::SPH_LEN;

const EXIT: u64 = 0xe300_0000_0007_000f;
/// A form that has no lowering (a surface store, `SUST`).
const SUST: u64 = 0xeb20_0000_0000_0000;

fn carved(sph0: u32, words: [u64; 3]) -> Vec<u8> {
    let mut b = Vec::new();
    if sph0 != 0 {
        b.extend(sph0.to_le_bytes());
        b.resize(SPH_LEN, 0);
    }
    b.extend(0u64.to_le_bytes());
    for w in words {
        b.extend(w.to_le_bytes());
    }
    b
}

#[test]
fn a_fragment_program_keeps_its_stage_and_its_exit() {
    let p = carved_program(&carved(2 | 3 << 5 | 5 << 10, [EXIT, EXIT, EXIT]));
    assert_eq!(p.stage(), Stage::Fragment);
    assert!(p.code.first().is_some_and(Result::is_ok), "{:?}", p.code);
}

#[test]
fn a_program_with_a_stop_carries_the_reason_not_a_panic() {
    let p = carved_program(&carved(2 | 3 << 5 | 5 << 10, [SUST, EXIT, EXIT]));
    assert!(
        p.code.iter().any(Result::is_err),
        "a form with no lowering must reach the translator as an error: {:?}",
        p.code
    );
}

#[test]
fn bytes_that_are_no_program_are_an_error_too() {
    let p = carved_program(&[0xff; 7]);
    assert!(p.code.iter().any(Result::is_err));
}
