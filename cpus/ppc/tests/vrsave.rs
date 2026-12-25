//! VRSAVE, SPR 256: VMX's register save mask, a 32-bit register software
//! reads and writes and nothing else uses (Power ISA Book I, the vector
//! chapter). `mtspr` keeps the low word, `mfspr` zero-extends it, and a
//! CPU without VMX has no SPR 256.

use relift_cpu_ppc::lift::{LiftError, Options, lift_word};
use relift_cpu_ppc::{Profile, regs};
use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, State};

struct NoIntrinsics;

impl Intrinsics for NoIntrinsics {
    fn call(&mut self, name: &'static str, _: &[u128]) -> Result<u128, Error> {
        Err(Error::UnknownIntrinsic(name))
    }
}

/// `mfvrsave r4`, as a compiler emits it.
const MFVRSAVE_R4: u32 = 0x7C80_42A6;
/// `mtvrsave r5`.
const MTVRSAVE_R5: u32 = 0x7CA0_43A6;

fn run(word: u32, profile: Profile, st: &mut State) -> Result<(), LiftError> {
    let l = lift_word(word, 0x1_0000, &Options::new(profile))?;
    let mut mem = FlatMemory {
        base: 0,
        bytes: vec![0; 16],
    };
    interp::run(&l.block, st, &mut mem, &mut NoIntrinsics).expect("runs");
    Ok(())
}

#[test]
fn vrsave_round_trips_on_vmx_profiles() {
    for p in [Profile::CellPpe, Profile::Xenon] {
        assert!(p.has_vmx(), "{p:?}");
        let mut st = State::new(regs::regs().len());
        st.regs[regs::gpr(5).index()] = 0xFFFF_FFFF_8000_0FF1;
        st.regs[regs::gpr(4).index()] = 0x1234_5678_9ABC_DEF0;
        run(MTVRSAVE_R5, p, &mut st).expect("mtvrsave lifts");
        assert_eq!(
            st.regs[regs::VRSAVE.index()],
            0x8000_0FF1,
            "{p:?}: low word kept"
        );
        run(MFVRSAVE_R4, p, &mut st).expect("mfvrsave lifts");
        assert_eq!(
            st.regs[regs::gpr(4).index()],
            0x8000_0FF1,
            "{p:?}: zero-extended"
        );
    }
}

#[test]
fn vrsave_is_undefined_without_vmx() {
    for p in [Profile::Gekko, Profile::Broadway] {
        assert!(!p.has_vmx(), "{p:?}");
        for supervisor in [false, true] {
            let mut o = Options::new(p);
            o.supervisor = supervisor;
            for w in [MFVRSAVE_R4, MTVRSAVE_R5] {
                assert!(
                    matches!(lift_word(w, 0x1_0000, &o), Err(LiftError::Undefined(_))),
                    "{p:?} supervisor {supervisor}: {w:#010x}"
                );
            }
        }
    }
}
