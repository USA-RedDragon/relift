use relift_cpu_teak::lift_words;
use relift_ir::Next;

#[test]
fn absolute_and_relative_branch_targets() {
    for (word, target, fallthrough) in [
        (0x4180, 0x4321, 0x10002),
        (0x41b0, 0x34321, 0x10002),
        (0x53f0, 0x10040, 0x10001),
        (0x5400, 0xffc1, 0x10001),
        (0x57f0, 0x10000, 0x10001),
    ] {
        for cc in 0..16 {
            let block = lift_words(0x10000, &[word | cc, 0x4321]).expect("branch");
            block.verify().unwrap();
            match block.exit.next {
                Next::Const(pc) if cc == 0 => assert_eq!(pc, target),
                Next::Select {
                    taken, not_taken, ..
                } if cc != 0 => {
                    assert_eq!((taken, not_taken), (target, fallthrough));
                }
                _ => panic!("wrong branch {word:04x} condition {cc}"),
            }
        }
    }
    assert!(lift_words(0, &[0x4180]).is_err());
}
#[test]
fn alb_status_write_follows_flag_update() {
    use relift_ir::interp::{FlatMemory, NoIntrinsics, State, run};
    let mut state = State::new(102);
    let mut mem = FlatMemory {
        base: 0,
        bytes: vec![],
    };
    let block = lift_words(0, &[0x0039, 0xc55d]).unwrap();
    run(&block, &mut state, &mut mem, &mut NoIntrinsics).unwrap();
    assert_eq!(state.regs[25], 0x0102);
}
