//! What sets the Cell PPE (the PlayStation 3's PowerPC) apart from Xenon:
//! no VMX128, user code in 64-bit mode, and a 128-byte line for `dcbz`
//! (Cell Broadband Engine Programming Handbook 1.1: "the DCache line size
//! for the dcbz instruction is 128 bytes").

use relift_cpu_ppc::lift::{Options, lift_word};
use relift_cpu_ppc::{DecodeError, Encoding, Profile, decode, regs};
use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, State};

struct NoIntrinsics;

impl Intrinsics for NoIntrinsics {
    fn call(&mut self, name: &'static str, _: &[u128]) -> Result<u128, Error> {
        Err(Error::UnknownIntrinsic(name))
    }
}

/// `vand128 v0, v0, v0` (opcode 5, Xenon's 7-bit register fields).
const VAND128: u32 = 0x1400_0210;
/// `vaddubm v1, v2, v3`: VMX proper.
const VADDUBM: u32 = 0x1022_1800;
/// `dcbz r0, r3`.
const DCBZ: u32 = 0x7C00_1FEC;
/// `dcbz128 r0, r3` (Xenon's `dcbz` with L = 1).
const DCBZ128: u32 = 0x7C20_1FEC;

#[test]
fn the_cell_ppe_has_vmx_but_not_vmx128() {
    assert_eq!(decode(VADDUBM, Profile::CellPpe), Ok(Encoding::Vaddubm));
    assert_eq!(decode(VAND128, Profile::Xenon), Ok(Encoding::Vand128));
    assert_eq!(
        decode(VAND128, Profile::CellPpe),
        Err(DecodeError::NotOnProfile(VAND128, Encoding::Vand128))
    );
}

#[test]
fn the_cell_ppe_runs_in_64_bit_mode() {
    assert!(Profile::CellPpe.is_64());
    assert!(Profile::CellPpe.mode64());
    assert!(!Profile::Xenon.mode64());
    let o = Options::new(Profile::CellPpe);
    assert!(o.mode64);
}

/// Bytes zeroed by `word` at the line holding 0x1_0000 + 0x45, from memory
/// filled with 0xFF: the extent of the zeroed run.
fn zeroed(word: u32, profile: Profile) -> (u64, u64) {
    let base = 0x1_0000u64;
    let mut mem = FlatMemory {
        base,
        bytes: vec![0xFF; 0x400],
    };
    let mut st = State::new(regs::regs().len());
    st.regs[regs::gpr(3).index()] = u128::from(base + 0x145);
    let l = lift_word(word, 0x2_0000, &Options::new(profile)).expect("lifts");
    interp::run(&l.block, &mut st, &mut mem, &mut NoIntrinsics).expect("runs");
    let z: Vec<usize> = (0..0x400).filter(|&i| mem.bytes[i] == 0).collect();
    (z[0] as u64, z.len() as u64)
}

#[test]
fn dcbz_zeroes_the_profiles_line() {
    // 0x145 is in the 32-byte line at 0x140 and the 128-byte line at 0x100.
    assert_eq!(zeroed(DCBZ, Profile::Xenon), (0x140, 32));
    assert_eq!(zeroed(DCBZ128, Profile::Xenon), (0x100, 128));
    assert_eq!(zeroed(DCBZ, Profile::CellPpe), (0x100, 128));
    assert_eq!(zeroed(DCBZ128, Profile::CellPpe), (0x100, 128));
}
