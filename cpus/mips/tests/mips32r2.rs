use relift_cpu_mips::mips32r2::{lift, regs};
use relift_ir::interp::{self, FlatMemory, NoIntrinsics, State};
use relift_ir::{Endian, Flow, Op, Width};

fn bytes(word: u32, endian: Endian) -> [u8; 4] {
    match endian {
        Endian::Big => word.to_be_bytes(),
        Endian::Little => word.to_le_bytes(),
    }
}

#[test]
fn startup_slice_executes_with_both_byte_orders() {
    const BASE: u32 = 0x9000_0000;
    for endian in [Endian::Big, Endian::Little] {
        let mut state = State::new(32);
        let mut mem = FlatMemory {
            base: u64::from(BASE),
            bytes: bytes(0x8123_4567, endian).to_vec(),
        };
        let mut run = |pc, word, slot: Option<u32>| {
            let slot = slot.map(|w| bytes(w, endian));
            let lifted = lift::lift(
                pc,
                &bytes(word, endian),
                slot.as_ref().map(|w| &w[..]),
                endian,
            )
            .expect("MIPS32r2 startup word lifts");
            let block = lifted.block;
            assert_eq!(block.addr_width, Width::W32);
            assert!(
                !block
                    .insts
                    .iter()
                    .any(|i| matches!(i.op, Op::Tick(_) | Op::TickIf(..)))
            );
            let out = interp::run(&block, &mut state, &mut mem, &mut NoIntrinsics).expect("runs");
            (out.next, out.flow, state.regs.clone())
        };
        run(0x1000, 0x3c08_9000, None);
        run(0x1004, 0x2508_fffc, None);
        let (_, _, gpr) = run(0x1008, 0x8d09_0004, None);
        assert_eq!(gpr[regs::gpr(9).index()], 0x8123_4567);
        let (next, _, gpr) = run(0x100c, 0x1520_0003, Some(0x2409_0000));
        assert_eq!(next, 0x101c);
        assert_eq!(gpr[regs::gpr(9).index()], 0);
        let (next, _, gpr) = run(0x101c, 0x1520_fffb, Some(0x2409_0001));
        assert_eq!(next, 0x1024);
        assert_eq!(gpr[regs::gpr(9).index()], 1);
        let (next, _, gpr) = run(0xffff_fffc, 0x1520_fffe, Some(0x0009_5040));
        assert_eq!(next, 0xffff_fff8);
        assert_eq!(gpr[regs::gpr(10).index()], 2);
        let (_, flow, gpr) = run(0x1024, 0x8d09_0005, None);
        assert_eq!(flow, Flow::Trap(lift::ADDRESS_ERROR_LOAD));
        assert_eq!(gpr[regs::gpr(9).index()], 1);
        let (_, flow, _) = run(0x1028, 0x1520_0002, Some(0x8d09_0005));
        assert_eq!(flow, Flow::Trap(lift::ADDRESS_ERROR_LOAD | lift::IN_DELAY));
        run(0x102c, 0x2400_0001, None);
        let (_, _, gpr) = run(0x1030, 0, None);
        assert_eq!(gpr[0], 0);
        let (next, flow, _) = run(0xffff_fffc, 0x0001_234c, None);
        assert_eq!((next, flow), (0, Flow::Trap(lift::SYSCALL)));
    }
}

#[test]
fn bad_forms_and_missing_delay_slots_have_named_stops() {
    let err = |word: &[u8], slot: Option<&[u8]>| match lift::lift(0x1000, word, slot, Endian::Big) {
        Ok(_) => panic!("instruction unexpectedly lifted"),
        Err(err) => err.to_string(),
    };
    assert!(err(&[0xff; 4], None).contains("unsupported MIPS32r2"));
    assert!(err(&0x1520_0001_u32.to_be_bytes(), None).contains("missing delay slot"));
    assert!(err(&0x1520_0001_u32.to_be_bytes(), Some(&[0; 3])).contains("truncated"));
    assert!(
        err(
            &0x1520_0001_u32.to_be_bytes(),
            Some(&0x1520_0001_u32.to_be_bytes())
        )
        .contains("BNE in delay slot")
    );
    assert!(
        err(
            &0x1520_0001_u32.to_be_bytes(),
            Some(&0x0000_000c_u32.to_be_bytes())
        )
        .contains("SYSCALL in delay slot")
    );
}
