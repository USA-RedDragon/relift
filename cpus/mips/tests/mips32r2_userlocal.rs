use relift_cpu_mips::mips32r2::{lift, regs};
use relift_ir::interp::{self, FlatMemory, NoIntrinsics, State};
use relift_ir::{Endian, Flow};

const RDHWR_T0_29: u32 = 0x7c08_e83b;

fn bytes(word: u32, endian: Endian) -> [u8; 4] {
    match endian {
        Endian::Big => word.to_be_bytes(),
        Endian::Little => word.to_le_bytes(),
    }
}

#[test]
fn userlocal_is_read_as_a_32_bit_guest_register() {
    for endian in [Endian::Big, Endian::Little] {
        let block = lift::lift(0x1000, &bytes(RDHWR_T0_29, endian), None, endian)
            .unwrap_or_else(|error| panic!("{RDHWR_T0_29:#010x}: {error}"))
            .block;
        let mut state = State::new(regs::file().len());
        let userlocal = regs::file()
            .find("CP0UserLocal")
            .expect("UserLocal register");
        state.regs[userlocal.index()] = 0x8123_4567;
        state.regs[8] = 7;
        let mut memory = FlatMemory {
            base: 0,
            bytes: Vec::new(),
        };
        let out = interp::run(&block, &mut state, &mut memory, &mut NoIntrinsics).expect("runs");
        assert_eq!(out.flow, Flow::Jump);
        assert_eq!(out.next, 0x1004);
        assert_eq!(state.regs[8], 0x8123_4567);
        assert_eq!(state.regs[userlocal.index()], 0x8123_4567);
    }
}

#[test]
fn rdhwr_leaves_count_and_other_hardware_registers_unsupported() {
    for endian in [Endian::Big, Endian::Little] {
        for selector in (0..32).filter(|&n| n != 29) {
            let word = (RDHWR_T0_29 & !(31 << 11)) | (selector << 11);
            assert!(lift::lift(0x1000, &bytes(word, endian), None, endian).is_err());
        }
    }
}
