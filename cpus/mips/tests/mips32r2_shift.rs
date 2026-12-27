use relift_cpu_mips::mips32r2::{lift, regs};
use relift_ir::Endian;
use relift_ir::interp::{self, FlatMemory, NoIntrinsics, State};

#[test]
fn shifts_use_the_low_five_bits_and_distinguish_signed_and_rotated_words() {
    let cases = [
        (0x0008_5102u32, 0, 0x0812_3456),
        (0x0008_5103, 0, 0xf812_3456),
        (0x0128_5004, 35, 0x091a_2b38),
        (0x0128_5006, 35, 0x1024_68ac),
        (0x0128_5007, 35, 0xf024_68ac),
        (0x0028_5202, 0, 0x6781_2345),
        (0x0028_5002, 0, 0x8123_4567),
        (0x0128_5046, 36, 0x7812_3456),
        (0x0128_5046, 32, 0x8123_4567),
    ];
    for endian in [Endian::Big, Endian::Little] {
        for (word, count, expected) in cases {
            let bytes = match endian {
                Endian::Big => word.to_be_bytes(),
                Endian::Little => word.to_le_bytes(),
            };
            let block = lift::lift(0x1000, &bytes, None, endian)
                .unwrap_or_else(|e| panic!("{word:#010x}: {e}"))
                .block;
            let mut state = State::new(regs::file().len());
            state.regs[regs::gpr(8).index()] = 0x8123_4567;
            state.regs[regs::gpr(9).index()] = count;
            let mut memory = FlatMemory {
                base: 0,
                bytes: Vec::new(),
            };
            interp::run(&block, &mut state, &mut memory, &mut NoIntrinsics).expect("runs");
            assert_eq!(state.regs[regs::gpr(10).index()], expected, "{word:#010x}");
        }
    }
}
