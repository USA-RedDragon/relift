use relift_cpu_x86::lift::lift_bytes64_zen2;
use relift_cpu_x86::regs64 as regs;
use relift_ir::Flow;
use relift_ir::interp::{Error, FlatMemory, NoIntrinsics, State, run};

fn state(bx: u64) -> State {
    let mut state = State::new(regs::regs().len());
    state.regs[regs::gpr(0).index()] = 0x1234_5678_9abc_de81;
    state.regs[regs::gpr(3).index()] = u128::from(bx);
    state.regs[regs::FS_BASE.index()] = 0x2000;
    state.regs[regs::GS_BASE.index()] = 0x4000;
    for r in [
        regs::CF,
        regs::PF,
        regs::AF,
        regs::ZF,
        regs::SF,
        regs::OF,
        regs::DF,
    ] {
        state.regs[r.index()] = 1;
    }
    state
}

#[test]
fn xlat_uses_unsigned_al_and_wraps_the_offset_before_adding_the_segment_base() {
    let cases: &[(&[u8], u64, u64)] = &[
        (&[0xd7], 0x1_0000_0010, 0x1_0000_0091),
        (&[0x67, 0xd7], 0x1234_5678_ffff_fff0, 0x71),
        (&[0x64, 0xd7], 0x1_0000_0010, 0x1_0000_2091),
        (&[0x65, 0xd7], 0x1_0000_0010, 0x1_0000_4091),
        (&[0x64, 0x67, 0xd7], 0x1234_5678_ffff_fff0, 0x2071),
        (&[0x65, 0x67, 0xd7], 0x1234_5678_ffff_fff0, 0x4071),
    ];
    for &(code, bx, address) in cases {
        let lifted = lift_bytes64_zen2(code, 0x1000).expect("XLATB template");
        assert_eq!(lifted.len as usize, code.len());
        let mut st = state(bx);
        let mut expected = st.regs.clone();
        expected[regs::gpr(0).index()] = 0x1234_5678_9abc_de2a;
        let mut mem = FlatMemory {
            base: address,
            bytes: vec![0x2a],
        };
        let step = run(&lifted.block, &mut st, &mut mem, &mut NoIntrinsics)
            .expect("XLATB reads exactly one byte");
        assert_eq!(step.flow, Flow::Jump);
        assert_eq!(step.next, 0x1000 + code.len() as u64);
        assert_eq!(st.regs, expected, "{code:02x?}");
        assert_eq!(mem.bytes, [0x2a]);
    }
}

#[test]
fn xlat_memory_fault_leaves_registers_and_flags_unchanged() {
    let lifted = lift_bytes64_zen2(&[0x65, 0x67, 0xd7], 0x1000).expect("XLATB template");
    let mut st = state(0x1234_5678_ffff_fff0);
    let before = st.regs.clone();
    let mut mem = FlatMemory {
        base: 0x4070,
        bytes: vec![0x2a],
    };
    assert!(matches!(
        run(&lifted.block, &mut st, &mut mem, &mut NoIntrinsics),
        Err(Error::Fault(_))
    ));
    assert_eq!(st.regs, before);
    assert_eq!(mem.bytes, [0x2a]);
}
