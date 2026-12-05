//! The lifted instructions on the IR interpreter against known answers:
//! Xenia's PowerPC test corpus on the Xenon profile, and checks of the
//! 32-bit profile's mode rules.

mod xenia_kat;

use relift_cpu_ppc::lift::{LiftError, Options, lift_word};
use relift_cpu_ppc::{DecodeError, Encoding, Profile, decode, regs};
use relift_ir::Flow;
use relift_ir::interp::{self, FlatMemory, NoIntrinsics, State};

const PC: u64 = 0x8201_0000;

struct Cpu {
    st: State,
    mem: FlatMemory,
    profile: Profile,
}

impl Cpu {
    fn new(profile: Profile) -> Cpu {
        Cpu {
            st: State::new(regs::regs().len()),
            mem: FlatMemory {
                base: 0,
                bytes: vec![0; 0x1_0000],
            },
            profile,
        }
    }

    fn gpr(&self, n: u8) -> u64 {
        self.st.regs[regs::gpr(n).index()] as u64
    }

    fn set_gpr(&mut self, n: u8, v: u64) {
        self.st.regs[regs::gpr(n).index()] = u128::from(v);
    }

    fn cr_field(&self, n: u8) -> u8 {
        (0..4).fold(0, |a, i| {
            (a << 1) | self.st.regs[regs::cr(4 * n + i).index()] as u8
        })
    }

    /// Runs `words` from `PC` straight through; gives where the last went.
    fn run(&mut self, words: &[u32]) -> Result<(u64, Flow), LiftError> {
        let opts = Options {
            profile: self.profile,
        };
        let mut pc = PC;
        let mut last = (PC, Flow::Jump);
        for w in words {
            let l = lift_word(*w, pc, &opts)?;
            l.block.verify().expect("verifies");
            let out = interp::run(&l.block, &mut self.st, &mut self.mem, &mut NoIntrinsics)
                .expect("runs");
            last = (out.next, out.flow);
            pc += 4;
        }
        Ok(last)
    }
}

/// Every Xenia test whose instructions are all in the lifted subset gives
/// its answers; the rest are counted, and the count may only fall.
#[test]
fn xenia_corpus_integer_tests_pass_on_xenon() {
    let mut passed = 0;
    let mut outside = Vec::new();
    let mut wrong = Vec::new();
    for k in xenia_kat::KATS {
        let mut c = Cpu::new(Profile::Xenon);
        for (r, v) in k.ins {
            c.set_gpr(*r, *v);
        }
        match c.run(k.code) {
            Err(LiftError::Decode(DecodeError::Unallocated(w))) => {
                outside.push(format!("{} ({w:#010x})", k.name));
                continue;
            }
            Err(e) => panic!("{}: {e}", k.name),
            Ok(_) => {}
        }
        let bad: Vec<String> = k
            .outs
            .iter()
            .filter(|(r, v)| c.gpr(*r) != *v)
            .map(|(r, v)| format!("r{r} {:#x} want {v:#x}", c.gpr(*r)))
            .collect();
        if bad.is_empty() {
            passed += 1;
        } else {
            wrong.push(format!("{}: {}", k.name, bad.join(", ")));
        }
    }
    assert!(
        wrong.is_empty(),
        "{} wrong:\n{}",
        wrong.len(),
        wrong.join("\n")
    );
    assert!(
        outside.len() <= OUTSIDE_SUBSET,
        "{} tests use instructions outside the subset (ceiling {OUTSIDE_SUBSET}):\n{}",
        outside.len(),
        outside.join("\n")
    );
    assert!(passed > 0);
}

/// Xenia tests that use instructions not lifted yet (FPU, VMX, traps and
/// the rest of the model): a ratchet that only falls.
const OUTSIDE_SUBSET: usize = 352;

#[test]
fn decodes_known_words() {
    for (w, e) in [
        (0x7d65_ca14, Encoding::Add),
        (0x3860_0001, Encoding::Addi),
        (0x5463_103a, Encoding::Rlwinm),
        (0x4e80_0020, Encoding::Bclr),
        (0x4800_0010, Encoding::B),
        (0x4182_0008, Encoding::Bc),
        (0x7c08_02a6, Encoding::Mfspr),
        (0xf821_ff81, Encoding::Stdu),
        (0x4400_0002, Encoding::Sc),
    ] {
        assert_eq!(decode(w, Profile::Xenon), Ok(e), "{w:#010x}");
    }
}

#[test]
fn a_32_bit_profile_has_no_64_bit_instructions() {
    for w in [0xf821_ff81u32, 0xe861_0008, 0x7c63_07b4, 0x7863_0020] {
        assert!(matches!(
            decode(w, Profile::Gekko),
            Err(DecodeError::NotOnProfile(..))
        ));
        assert!(decode(w, Profile::Xenon).is_ok());
    }
}

#[test]
fn carry_and_cr0_use_the_low_word() {
    let addc_dot = 0x7c64_2815;
    for (p, r3) in [(Profile::Xenon, 0x1_0000_0000u64), (Profile::Gekko, 0)] {
        let mut c = Cpu::new(p);
        c.set_gpr(4, 0xFFFF_FFFF);
        c.set_gpr(5, 1);
        c.run(&[addc_dot]).expect("lifts");
        assert_eq!(c.st.regs[regs::CA.index()], 1, "{p:?} CA");
        assert_eq!(c.cr_field(0), 0b0010, "{p:?} CR0");
        assert_eq!(c.gpr(3), r3, "{p:?} r3");
    }
}

#[test]
fn branches_end_blocks_with_their_kind() {
    let mut c = Cpu::new(Profile::Gekko);
    assert_eq!(
        c.run(&[0x4800_0011]).expect("bl"),
        (PC + 0x10, Flow::Call { ret: PC + 4 })
    );
    assert_eq!(c.st.regs[regs::LR.index()], u128::from(PC + 4));
    assert_eq!(c.run(&[0x4e80_0020]).expect("blr"), (PC + 4, Flow::Return));
    c.st.regs[regs::CTR.index()] = 2;
    assert_eq!(
        c.run(&[0x4200_fff0]).expect("bdnz"),
        (PC - 0x10, Flow::Jump)
    );
    assert_eq!(c.run(&[0x4200_fff0]).expect("bdnz"), (PC + 4, Flow::Jump));
    assert_eq!(c.st.regs[regs::CTR.index()], 0);
}

#[test]
fn division_by_zero_gives_the_750_results() {
    let divw = 0x7c64_2bd6;
    let divwu = 0x7c64_2b96;
    for (w, a, want) in [
        (divw, 0xFFFF_FFF0u64, 0xFFFF_FFFFu64),
        (divw, 7, 0),
        (divwu, 0xFFFF_FFF0, 0),
    ] {
        let mut c = Cpu::new(Profile::Gekko);
        c.set_gpr(4, a);
        c.set_gpr(5, 0);
        c.run(&[w]).expect("lifts");
        assert_eq!(c.gpr(3), want, "{w:#010x} {a:#x}");
    }
}

#[test]
fn sc_is_a_trap() {
    let mut c = Cpu::new(Profile::Gekko);
    let (next, flow) = c.run(&[0x4400_0002]).expect("sc");
    assert_eq!(
        (next, flow),
        (PC + 4, Flow::Trap(relift_cpu_ppc::lift::SC_TRAP))
    );
}
