use relift_cpu_mips::mips32r2::lift;
use relift_ir::{Endian, Op, Order};

fn bytes(word: u32, endian: Endian) -> [u8; 4] {
    match endian {
        Endian::Big => word.to_be_bytes(),
        Endian::Little => word.to_le_bytes(),
    }
}

#[test]
fn sync_zero_emits_a_full_fence_and_other_types_stop() {
    for endian in [Endian::Big, Endian::Little] {
        let sync = bytes(0x0000_000f, endian);
        let block = lift::lift(0x1000, &sync, None, endian)
            .unwrap_or_else(|err| panic!("SYNC 0: {err}"))
            .block;
        assert_eq!(
            block
                .insts
                .iter()
                .filter(|inst| matches!(inst.op, Op::Fence(Order::SeqCst)))
                .count(),
            1
        );
        for stype in 1..32 {
            let other = bytes(0x0000_000f | (stype << 6), endian);
            assert!(matches!(
                lift::lift(0x1000, &other, None, endian),
                Err(lift::LiftError::Unsupported(_))
            ));
        }
    }
}
