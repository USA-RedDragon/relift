use relift_cpu_mips::mips32r2::{lift, regs};
use relift_ir::interp::{self, FlatMemory, NoIntrinsics, State};
use relift_ir::{Endian, Flow};

fn bytes(word: u32, endian: Endian) -> [u8; 4] {
    match endian {
        Endian::Big => word.to_be_bytes(),
        Endian::Little => word.to_le_bytes(),
    }
}

fn execute(endian: Endian, pc: u32, word: u32, slot: u32, source: u32) -> (Flow, u64, State) {
    let block = lift::lift(pc, &bytes(word, endian), Some(&bytes(slot, endian)), endian)
        .unwrap_or_else(|error| panic!("{word:#010x}: {error}"))
        .block;
    let mut state = State::new(regs::file().len());
    state.regs[8] = u128::from(source);
    state.regs[31] = u128::from(source);
    let mut memory = FlatMemory {
        base: 0,
        bytes: Vec::new(),
    };
    let out = interp::run(&block, &mut state, &mut memory, &mut NoIntrinsics).expect("runs");
    (out.flow, out.next, state)
}

#[test]
fn ordinary_branches_always_run_their_delay_slot() {
    for endian in [Endian::Big, Endian::Little] {
        for (word, yes, no, link) in [
            (0x1100_0002, 0, 1, false),
            (0x1900_0002, 0, 1, false),
            (0x1d00_0002, 1, 0, false),
            (0x0500_0002, u32::MAX, 0, false),
            (0x0501_0002, 0, u32::MAX, false),
            (0x0510_0002, u32::MAX, 0, true),
            (0x0511_0002, 0, u32::MAX, true),
        ] {
            for (value, target) in [(yes, 0x100c), (no, 0x1008)] {
                let (_, next, state) = execute(endian, 0x1000, word, 0x240a_002a, value);
                assert_eq!(next, target, "{word:#010x}");
                assert_eq!(state.regs[10], 42);
                assert_eq!(
                    state.regs[31],
                    if link { 0x1008 } else { u128::from(value) }
                );
            }
        }
    }
}

#[test]
fn jumps_use_the_pre_slot_target_and_mark_conventional_links() {
    for endian in [Endian::Big, Endian::Little] {
        let (_, next, state) = execute(endian, 0x1fff_fffc, 0x0800_0040, 0x240a_002a, 0);
        assert_eq!(next, 0x2000_0100);
        assert_eq!(state.regs[10], 42);
        let (flow, next, state) = execute(endian, 0x1fff_fffc, 0x0c00_0040, 0x27ea_0000, 0);
        assert_eq!(flow, Flow::Call { ret: 0x2000_0004 });
        assert_eq!(next, 0x2000_0100);
        assert_eq!(state.regs[10], 0x2000_0004);
        let (flow, next, state) = execute(endian, 0x1000, 0x0100_f809, 0x2408_0000, 0x3456);
        assert_eq!(flow, Flow::Call { ret: 0x1008 });
        assert_eq!(next, 0x3456);
        assert_eq!(state.regs[31], 0x1008);
        assert_eq!(state.regs[8], 0);
        let (flow, next, state) = execute(endian, 0x1000, 0x03e0_0008, 0x241f_0000, 0x3456);
        assert_eq!(flow, Flow::Return);
        assert_eq!(next, 0x3456);
        assert_eq!(state.regs[31], 0);
    }
}
