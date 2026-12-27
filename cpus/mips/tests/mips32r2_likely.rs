use relift_cpu_mips::mips32r2::{lift, regs};
use relift_ir::Endian;
use relift_ir::interp::{self, FlatMemory, NoIntrinsics, State};

fn bytes(word: u32, endian: Endian) -> [u8; 4] {
    match endian {
        Endian::Big => word.to_be_bytes(),
        Endian::Little => word.to_le_bytes(),
    }
}

#[test]
fn likely_branches_execute_only_the_taken_delay_slot_and_link_at_pc_plus_eight() {
    let cases = [
        (0x5109_0002_u32, 5, 5_u32, 4, false),
        (0x5509_0002, 4, 5, 5, false),
        (0x5900_0002, 0, 0, 1, false),
        (0x5d00_0002, 1, 0, 0, false),
        (0x0502_0002, u32::MAX, 0, 0, false),
        (0x0503_0002, 0, 0, u32::MAX, false),
        (0x0512_0002, u32::MAX, 0, 0, true),
        (0x0513_0002, 0, 0, u32::MAX, true),
    ];
    for endian in [Endian::Big, Endian::Little] {
        for (word, yes, rhs, no, link) in cases {
            let encoded = bytes(word, endian);
            let slot = bytes(0x2610_0001, endian);
            for (lhs, taken) in [(yes, true), (no, false)] {
                let block = lift::lift(0x1000, &encoded, Some(&slot), endian)
                    .unwrap_or_else(|err| panic!("{word:#010x}: {err}"))
                    .block;
                let mut state = State::new(regs::file().len());
                state.regs[regs::gpr(8).index()] = u128::from(lhs);
                state.regs[regs::gpr(9).index()] = u128::from(rhs);
                state.regs[regs::gpr(16).index()] = 31;
                state.regs[regs::gpr(31).index()] = 0x2222_3333;
                let mut mem = FlatMemory {
                    base: 0,
                    bytes: Vec::new(),
                };
                let out =
                    interp::run(&block, &mut state, &mut mem, &mut NoIntrinsics).expect("runs");
                assert_eq!(out.next, if taken { 0x100c } else { 0x1008 });
                assert_eq!(
                    state.regs[regs::gpr(16).index()],
                    if taken { 32 } else { 31 }
                );
                assert_eq!(
                    state.regs[regs::gpr(31).index()],
                    if link { 0x1008 } else { 0x2222_3333 }
                );
            }
            let bne = bytes(0x1509_0002, endian);
            let err = match lift::lift(0x1000, &bne, Some(&encoded), endian) {
                Ok(_) => panic!("{word:#010x} unexpectedly allowed in a delay slot"),
                Err(err) => err.to_string(),
            };
            assert!(err.contains("in delay slot"), "{err}");
        }
    }
}
