use relift_emit_check::{Input, Mix, Printer, Profile, Sizes, Snap, check_seeded};
use relift_ir::Block;

use super::ops::Wasm;

struct Corrupt<W>(W);

impl<W: Printer> Printer for Corrupt<W> {
    fn profile(&self) -> Profile {
        self.0.profile()
    }

    fn run(&mut self, blocks: &[Block], runs: &[(usize, &Input)]) -> Vec<Snap> {
        let mut got = self.0.run(blocks, runs);
        for snap in &mut got {
            snap.regs[0] ^= 1;
        }
        got
    }
}

#[test]
fn seeded_wasm_mismatch_replays_with_identical_observables() {
    let sizes = Sizes {
        blocks: 3,
        states: 2,
        batch: 3,
    };
    let label = "diagnostic-replay";
    let mut wasm = Wasm::new();
    let clean = check_seeded(&mut wasm, label, Mix::Newer, sizes, 73);
    assert_eq!(clean.total, 6);
    assert_eq!(clean.matched, clean.total);
    assert!(clean.first.is_none(), "clean replay: {:?}", clean.first);

    let mut altered = Corrupt(wasm);
    let mut mismatch = |seed| {
        let report = check_seeded(&mut altered, label, Mix::Newer, sizes, seed);
        assert_eq!(report.matched, 0);
        report.first.expect("the register corruption is detected")
    };
    let first = mismatch(73);
    assert!(first.contains("seed=73"));
    assert!(first.contains(label));
    assert_eq!(first, mismatch(73));
    let other = mismatch(74);
    assert_ne!(
        first.split_once('\n').unwrap().1,
        other.split_once('\n').unwrap().1
    );
}
