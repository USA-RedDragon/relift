use relift_cpu_teak::lift_sequenced;
#[test]
fn sequence_precedes_the_instruction_and_preserves_pc_overflow() {
    use relift_ir::interp::{FlatMemory, NoIntrinsics, State, run};
    let mut state = State::new(102);
    let mut mem = FlatMemory {
        base: 0,
        bytes: vec![],
    };
    let mut step = |st: &mut State, pc, word| {
        let block = lift_sequenced(pc, &[word]).unwrap();
        run(&block, st, &mut mem, &mut NoIntrinsics).unwrap().next
    };
    state.regs[86] = 1;
    state.regs[22] = 2;
    state.regs[45] = 0x9000;
    state.regs[87] = 0x1234;
    state.regs[88] = 0xfffe;
    state.regs[89] = 0x0302;
    state.regs[40] = 1;
    assert_eq!(step(&mut state, 0x3ffff, 0), 0x21234);
    assert_eq!(state.regs[40], 0);
    assert_eq!(state.regs[22], 1);
    assert_eq!(step(&mut state, 0x3ffff, 0), 0x3ffff);
    assert_eq!(state.regs[45], 0);
    assert_eq!(step(&mut state, 0x3ffff, 0), 0x40000);
    assert_eq!(step(&mut state, 0, 0x57e0), u64::from(u32::MAX));
    state.regs[14] = 0xa55a;
    step(&mut state, 0, 0x5eb0);
    assert_eq!(state.regs[30], 0xa55a);
}
#[test]
fn page_change_and_stack_round_trip() {
    use relift_ir::interp::{Error, FlatMemory, Intrinsics, State, run};
    struct Bus(Vec<u128>);
    impl Intrinsics for Bus {
        fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, Error> {
            match (name, args) {
                ("teak_data_read", [0xffff]) => Ok(0xa55a),
                ("teak_data_write", [0xffff, v]) => {
                    self.0.push(*v);
                    Ok(0)
                }
                _ => panic!("{name}: {args:?}"),
            }
        }
    }
    let mut state = State::new(102);
    let mut mem = FlatMemory {
        base: 0,
        bytes: vec![],
    };
    let mut bus = Bus(Vec::new());
    state.regs[27] = 0xffff;
    for (pc, word) in [0x5dd1, 0xd7f4, 0x5eb2, 0xd7fc].into_iter().enumerate() {
        let block = lift_sequenced(pc as u32, &[word]).unwrap();
        let next = run(&block, &mut state, &mut mem, &mut bus).unwrap().next;
        if pc == 0 {
            assert_eq!(next, 1);
            assert_eq!(state.regs[14], 1);
        }
    }
    assert_eq!(state.regs[14], 0xa55a);
    assert_eq!(state.regs[28], 0xa55a);
    assert_eq!(bus.0, [0xa55a]);
}
