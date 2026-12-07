//! The lifted instructions on the IR interpreter against known answers:
//! Xenia's PowerPC test corpus on the Xenon profile, and checks of the
//! 32-bit profile's mode rules.

mod paired;
mod xenia_fp_kat;
mod xenia_kat;
mod xenia_vec_kat;

use relift_cpu_ppc::lift::{LiftError, Options, lift_word};
use relift_cpu_ppc::{DecodeError, Encoding, Profile, decode, regs};
use relift_ir::Flow;
use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, State};

const PC: u64 = 0x8201_0000;

/// The runtime's intrinsics as the tests give them: the FP core, a time
/// base that counts up, and guarded loads (from the block's entry memory)
/// and stores (applied after the block).
struct Rt {
    time: u64,
    base: u64,
    mem: Vec<u8>,
    stores: Vec<(usize, u128, usize)>,
}

impl Intrinsics for Rt {
    fn call(&mut self, name: &'static str, a: &[u128]) -> Result<u128, Error> {
        match name {
            relift_cpu_ppc::lift::LOAD_IF => {
                if a[0] & 1 == 0 {
                    return Ok(0);
                }
                let (at, n) = ((a[1] as u64 - self.base) as usize, a[2] as usize);
                Ok(self.mem[at..at + n]
                    .iter()
                    .fold(0, |v, b| (v << 8) | u128::from(*b)))
            }
            relift_cpu_ppc::lift::STORE_IF => {
                if a[0] & 1 == 1 {
                    let at = (a[1] as u64 - self.base) as usize;
                    self.stores.push((at, a[2], a[3] as usize));
                }
                Ok(0)
            }
            relift_cpu_ppc::fpcore::FCORE => Ok(relift_cpu_ppc::fpcore::eval(
                a[0] as u8,
                a[1] as u64,
                a[2] as u64,
                a[3] as u64,
                a[4] as u8,
            )),
            relift_cpu_ppc::lift::TIME_BASE => {
                self.time += 1;
                Ok(u128::from(self.time))
            }
            _ => Err(Error::UnknownIntrinsic(name)),
        }
    }
}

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

    fn fpr(&self, n: u8) -> u64 {
        self.st.regs[regs::fpr(n).index()] as u64
    }

    fn set_fpr(&mut self, n: u8, v: u64) {
        self.st.regs[regs::fpr(n).index()] = u128::from(v);
    }

    fn cr_field(&self, n: u8) -> u8 {
        (0..4).fold(0, |a, i| {
            (a << 1) | self.st.regs[regs::cr(4 * n + i).index()] as u8
        })
    }

    /// Runs `words` from `PC` straight through; gives where the last went.
    fn run(&mut self, words: &[u32]) -> Result<(u64, Flow), LiftError> {
        let opts = Options::new(self.profile);
        let mut pc = PC;
        let mut last = (PC, Flow::Jump);
        for w in words {
            let l = lift_word(*w, pc, &opts)?;
            l.block.verify().expect("verifies");
            let mut rt = Rt {
                time: 0,
                base: self.mem.base,
                mem: self.mem.bytes.clone(),
                stores: Vec::new(),
            };
            let out = interp::run(&l.block, &mut self.st, &mut self.mem, &mut rt).expect("runs");
            for (at, v, n) in rt.stores {
                self.mem.bytes[at..at + n].copy_from_slice(&v.to_be_bytes()[16 - n..]);
            }
            last = (out.next, out.flow);
            pc += 4;
        }
        Ok(last)
    }
}

/// Every Xenia general-register test lifts and gives its answers.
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
        outside.is_empty(),
        "{} tests use instructions outside the lifted set:\n{}",
        outside.len(),
        outside.join("\n")
    );
    assert!(passed > 0);
}

/// Every Xenia vector test (all 314) gives its answers on Xenon.
#[test]
fn xenia_corpus_vector_tests_pass_on_xenon() {
    let mut outside = Vec::new();
    let mut wrong = Vec::new();
    let mut passed = 0;
    for k in xenia_vec_kat::VEC_KATS {
        let mut c = Cpu::new(Profile::Xenon);
        c.mem.base = 0x1000_0000;
        for (r, v) in k.gins {
            c.set_gpr(*r, *v);
        }
        for (r, v) in k.vins {
            c.st.regs[regs::vr(*r).index()] = *v;
        }
        for (at, d) in k.mins {
            let o = (*at - c.mem.base) as usize;
            c.mem.bytes[o..o + d.len()].copy_from_slice(d);
        }
        match c.run(k.code) {
            Err(LiftError::Decode(
                DecodeError::Unallocated(w) | DecodeError::NotOnProfile(w, _),
            )) => {
                outside.push(format!("{} ({w:#010x})", k.name));
                continue;
            }
            Err(e) => {
                wrong.push(format!("{}: {e}", k.name));
                continue;
            }
            Ok(_) => {}
        }
        let mut bad = Vec::new();
        for (r, v) in k.gouts {
            if c.gpr(*r) != *v {
                bad.push(format!("r{r} {:#x} want {v:#x}", c.gpr(*r)));
            }
        }
        for (r, v) in k.vouts {
            let got = c.st.regs[regs::vr(*r).index()];
            if got != *v {
                bad.push(format!("v{r} {got:#034x} want {v:#034x}"));
            }
        }
        for (at, d) in k.mouts {
            let o = (*at - c.mem.base) as usize;
            if c.mem.bytes[o..o + d.len()] != **d {
                bad.push(format!(
                    "memory {at:#x} {:02x?} want {d:02x?}",
                    &c.mem.bytes[o..o + d.len()]
                ));
            }
        }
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
        outside.is_empty(),
        "{} tests use instructions outside the lifted set:\n{}",
        outside.len(),
        outside.join("\n")
    );
    assert!(xenia_vec_kat::VEC_LEFT_OUT.is_empty());
    assert_eq!(passed, 314);
}

/// Every vector instruction of Xenia's opcode table decodes on Xenon to the
/// encoding of the same name.
#[test]
fn xenia_vector_opcode_table_decodes_on_xenon() {
    let mut wrong = Vec::new();
    for (name, word) in xenia_vec_kat::VEC_OPCODES {
        match decode(*word, Profile::Xenon) {
            Ok(e) if format!("{e:?}").eq_ignore_ascii_case(name) => {}
            other => wrong.push(format!("{name} {word:#010x}: {other:?}")),
        }
    }
    assert!(wrong.is_empty(), "{}", wrong.join("\n"));
    assert_eq!(xenia_vec_kat::VEC_OPCODES.len(), 239);
}

/// The VMX estimates: the special values the ISA gives for each, and spot
/// values of the Cell PPE's tables (Xenon's core design, not checked on a
/// Xenon).
#[test]
fn vmx_estimates() {
    let est = |word: u32, x: u32, nj: bool| {
        let mut c = Cpu::new(Profile::Xenon);
        c.st.regs[regs::vr(2).index()] = u128::from(x) * 0x0000_0001_0000_0001_0000_0001_0000_0001;
        c.st.regs[regs::VSCR.index()] = if nj { 0x1_0000 } else { 0 };
        c.run(&[word]).expect("lifts");
        c.st.regs[regs::vr(3).index()] as u32
    };
    let (vrefp, vrsqrtefp, vlogefp, vexptefp) =
        (0x1060_110a, 0x1060_114a, 0x1060_11ca, 0x1060_118a);
    for (w, x, want) in [
        (vrefp, 0x0000_0000, 0x7f80_0000),
        (vrefp, 0x8000_0000, 0xff80_0000),
        (vrefp, 0x7f80_0000, 0x0000_0000),
        (vrefp, 0xff80_0000, 0x8000_0000),
        (vrefp, 0x7fa0_0000, 0x7fe0_0000),
        (vrsqrtefp, 0x0000_0000, 0x7f80_0000),
        (vrsqrtefp, 0x7f80_0000, 0x0000_0000),
        (vrsqrtefp, 0xbf80_0000, 0x7fc0_0000),
        (vlogefp, 0x0000_0000, 0xff80_0000),
        (vlogefp, 0x7f80_0000, 0x7f80_0000),
        (vlogefp, 0xbf80_0000, 0x7fc0_0000),
        (vlogefp, 0x3f80_0000, 0x0000_0000),
        (vlogefp, 0x4100_0000, 0x4040_0000),
        (vexptefp, 0xff80_0000, 0x0000_0000),
        (vexptefp, 0x0000_0000, 0x3f80_0000),
        (vexptefp, 0x8000_0000, 0x3f80_0000),
        (vexptefp, 0x7f80_0000, 0x7f80_0000),
        (vexptefp, 0x4040_0000, 0x4100_0000),
    ] {
        assert_eq!(est(w, x, false), want, "{w:#x} of {x:#x}");
    }
    assert_eq!(
        est(vrefp, 0x4000_0000, false),
        0x3eff_f800,
        "1/2 from the table"
    );
    assert_eq!(
        est(vrefp, 0x0040_0000, true),
        0x7f80_0000,
        "NJ: a denormal is 0"
    );
    assert_eq!(
        est(vrefp, 0x0040_0000, false),
        0x7eff_f800,
        "IEEE: the reciprocal of 2^-127 is finite, just under 2^127"
    );
}

/// Every Xenia floating-point test gives its answers on Xenon.
#[test]
fn xenia_corpus_floating_point_tests_pass_on_xenon() {
    let mut wrong = Vec::new();
    for k in xenia_fp_kat::FP_KATS {
        let mut c = Cpu::new(Profile::Xenon);
        for (r, v) in k.gins {
            c.set_gpr(*r, *v);
        }
        for (r, v) in k.fins {
            c.set_fpr(*r, *v);
        }
        if let Err(e) = c.run(k.code) {
            wrong.push(format!("{}: {e}", k.name));
            continue;
        }
        for (r, v) in k.gouts {
            if c.gpr(*r) != *v {
                wrong.push(format!("{}: r{r} {:#x} want {v:#x}", k.name, c.gpr(*r)));
            }
        }
        for (r, v) in k.fouts {
            if c.fpr(*r) != *v {
                wrong.push(format!("{}: f{r} {:#x} want {v:#x}", k.name, c.fpr(*r)));
            }
        }
    }
    assert!(
        wrong.is_empty(),
        "{} wrong:\n{}",
        wrong.len(),
        wrong.join("\n")
    );
    assert_eq!(xenia_fp_kat::FP_KATS.len(), 44);
}

/// The FPSCR rules the QEMU comparison of `tests/prog/fp.c` leaves out,
/// against the ISA (FR, FX, compares) and the 750's hardware as Dolphin's
/// hardware tests show it (single-precision classes, `fctiw`'s high word,
/// the reserved bit).
#[test]
fn fpscr_rules_qemu_does_not_model() {
    let fpscr = |c: &Cpu| c.st.regs[regs::FPSCR.index()] as u32;
    let fadds = 0xec61_102a;
    let mut c = Cpu::new(Profile::Gekko);
    c.set_fpr(2, 0x3fb9_9999_9999_999a);
    c.run(&[fadds]).expect("fadds");
    assert_eq!(c.fpr(3), 0x3fb9_9999_a000_0000, "0.1 as a single rounds up");
    assert_eq!(fpscr(&c), 0x8206_4000, "FX XX FR FI and a positive normal");

    let fmuls = 0xec61_00b2;
    let mut c = Cpu::new(Profile::Gekko);
    c.set_fpr(1, 0x3ff0_0000_0000_0000);
    c.set_fpr(2, 0x36a0_0000_0000_0000);
    c.run(&[fmuls]).expect("fmuls");
    assert_eq!(
        fpscr(&c),
        0x0001_4000,
        "an exact single subnormal is classed as one"
    );

    let fcmpo = 0xfc81_1040;
    let mut c = Cpu::new(Profile::Xenon);
    c.set_fpr(2, 0x7ff8_0000_0000_0001);
    c.run(&[fcmpo]).expect("fcmpo");
    assert_eq!(fpscr(&c), 0xa008_1000, "VXVC and FU; C is not changed");
    assert_eq!(c.cr_field(1), 0b0001);

    let fctiw = 0xfc60_081c;
    for (p, want) in [
        (Profile::Gekko, 0xfff8_0000_0000_0001u64),
        (Profile::Xenon, 1),
    ] {
        let mut c = Cpu::new(p);
        c.set_fpr(1, 0x3ff0_0000_0000_0000);
        c.st.regs[regs::FPSCR.index()] = 0x0000_4000;
        c.run(&[fctiw]).expect("fctiw");
        assert_eq!(c.fpr(3), want, "{p:?}");
        assert_eq!(fpscr(&c), 0x0000_4000, "{p:?}: FPRF is not changed");
    }

    let mut c = Cpu::new(Profile::Xenon);
    c.set_fpr(1, 0xfff0_0000_0000_0000);
    c.run(&[fctiw]).expect("fctiw");
    assert_eq!(
        c.fpr(3),
        0xffff_ffff_8000_0000,
        "Xenon sign-extends (Xenia's -inf test)"
    );

    let mtfsb1_7 = 0xfce0_004c;
    let mut c = Cpu::new(Profile::Gekko);
    c.run(&[mtfsb1_7]).expect("mtfsb1");
    assert_eq!(fpscr(&c), 0xa100_0000, "VXSNAN sets FX and VX");

    let mtfsf_all = 0xfdfe_0d8e;
    let mut c = Cpu::new(Profile::Gekko);
    c.set_fpr(1, 0x0000_0000_ffff_ff00);
    c.run(&[mtfsf_all]).expect("mtfsf");
    assert_eq!(fpscr(&c) & 0x800, 0, "bit 11 is reserved");
}

/// Enabled overflow and underflow, non-IEEE mode and the estimates, through
/// the lifted instructions and FPSCR.
#[test]
fn fpscr_modes_and_estimates() {
    let fpscr = |c: &Cpu| c.st.regs[regs::FPSCR.index()] as u32;
    let fmul = 0xfc61_00b2;
    let mut c = Cpu::new(Profile::Gekko);
    c.st.regs[regs::FPSCR.index()] = 0x40;
    c.set_fpr(1, f64::MAX.to_bits());
    c.set_fpr(2, 4.0f64.to_bits());
    c.run(&[fmul]).expect("fmul");
    assert_eq!(c.fpr(3), 0x200f_ffff_ffff_ffff, "OE: exponent - 1536");
    assert_eq!(fpscr(&c), 0xd000_4040, "FX FEX OX, a positive normal");

    let mut c = Cpu::new(Profile::Gekko);
    c.st.regs[regs::FPSCR.index()] = 0x4;
    c.set_fpr(1, 0x0010_0000_0000_0000);
    c.set_fpr(2, 0x3fef_ffff_ffff_ffff);
    c.run(&[fmul]).expect("fmul");
    assert_eq!(c.fpr(3), 0, "NI flushes (Dolphin's cputest/ni.cpp)");

    let fres = 0xec60_0830;
    let frsqrte = 0xfc60_0834;
    for (p, res, rsq) in [
        (Profile::Gekko, 0.49993896484375, 0.99981689453125),
        (Profile::Xenon, 0.498046875, 0.970703125),
    ] {
        let mut c = Cpu::new(p);
        c.st.regs[regs::FPSCR.index()] = 0x4;
        c.set_fpr(1, 2.0f64.to_bits());
        c.run(&[fres]).expect("fres");
        assert_eq!(f64::from_bits(c.fpr(3)), res, "{p:?} fres");
        c.set_fpr(1, 1.0f64.to_bits());
        c.run(&[frsqrte]).expect("frsqrte");
        assert_eq!(f64::from_bits(c.fpr(3)), rsq, "{p:?} frsqrte");
    }
    let mut c = Cpu::new(Profile::Gekko);
    c.set_fpr(1, 0);
    c.run(&[fres]).expect("fres");
    assert_eq!(c.fpr(3), 0x7ff0_0000_0000_0000);
    assert_eq!(fpscr(&c) & 0x8400_0000, 0x8400_0000, "ZX");
    let mut c = Cpu::new(Profile::Xenon);
    c.set_fpr(1, 1);
    let (next, flow) = c.run(&[fres]).expect("fres");
    assert_eq!(
        (next, flow),
        (PC, Flow::Trap(relift_cpu_ppc::lift::FP_UNKNOWN)),
        "no source gives Xenon's value"
    );
}

/// Where Xenon's floating point differs from the 750's in this model, each
/// from its source: the Cell PPE handbook (non-IEEE mode, `mcrxr`), the
/// estimate tables, the 750's C rounding and paired-single fill (Dolphin),
/// and `fsqrt` and the 64-bit conversions, which only Xenon has.
#[test]
fn xenon_floating_point_differences() {
    let fdiv = 0xfc61_1024;
    let mut c = Cpu::new(Profile::Xenon);
    c.st.regs[regs::FPSCR.index()] = 0x4;
    c.set_fpr(1, 1.0f64.to_bits());
    c.set_fpr(2, 3.0f64.to_bits());
    let r = c.run(&[fdiv]).expect("fdiv");
    assert_eq!(
        r,
        (PC, Flow::Trap(relift_cpu_ppc::lift::FP_UNKNOWN)),
        "no source gives Xenon's non-IEEE divide"
    );
    assert_eq!(c.fpr(3), 0, "left unwritten");
    let mut c = Cpu::new(Profile::Gekko);
    c.st.regs[regs::FPSCR.index()] = 0x4;
    c.set_fpr(1, 1.0f64.to_bits());
    c.set_fpr(2, 3.0f64.to_bits());
    c.run(&[fdiv]).expect("fdiv");
    assert_eq!(
        c.fpr(3),
        (1.0f64 / 3.0).to_bits(),
        "the 750 divides exactly under NI"
    );
    let mut c = Cpu::new(Profile::Xenon);
    c.set_fpr(1, 1.0f64.to_bits());
    c.set_fpr(2, 3.0f64.to_bits());
    c.run(&[fdiv]).expect("fdiv");
    assert_eq!(c.fpr(3), (1.0f64 / 3.0).to_bits(), "IEEE mode on Xenon");

    let mcrxr = 0x7c00_0400;
    assert!(matches!(
        decode(mcrxr, Profile::Xenon),
        Err(DecodeError::NotOnProfile(_, Encoding::Mcrxr))
    ));
    assert_eq!(decode(mcrxr, Profile::Gekko), Ok(Encoding::Mcrxr));
    for (w, e) in [
        (0xfc60_102c_u32, Encoding::Fsqrt),
        (0xfc60_165c, Encoding::Fctid),
        (0xfc60_169c, Encoding::Fcfid),
    ] {
        assert_eq!(decode(w, Profile::Xenon), Ok(e));
        assert!(decode(w, Profile::Broadway).is_err(), "{e:?} is Xenon's");
    }
}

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
fn a_trap_whose_condition_holds_leaves_through_its_guard() {
    let twgt = 0x7d03_2008;
    for (a, b, trapped) in [(5u64, 3u64, true), (3, 5, false)] {
        let mut c = Cpu::new(Profile::Gekko);
        c.set_gpr(3, a);
        c.set_gpr(4, b);
        let (next, flow) = c.run(&[twgt]).expect("tw");
        if trapped {
            assert_eq!((next, flow), (PC, Flow::Trap(relift_cpu_ppc::lift::TRAP)));
        } else {
            assert_eq!((next, flow), (PC + 4, Flow::Jump));
        }
    }
}

#[test]
fn dcbz128_clears_128_bytes_on_xenon_and_dcbz_32_on_gekko() {
    for (p, n) in [(Profile::Xenon, 128usize), (Profile::Gekko, 32)] {
        let mut c = Cpu::new(p);
        c.mem.bytes[0xF00..0x1200].fill(0xAA);
        c.set_gpr(4, 0x1044);
        c.run(&[0x7c20_27ec]).expect("dcbz with L = 1");
        let base = 0x1044 & !(n - 1);
        assert!(c.mem.bytes[base..base + n].iter().all(|b| *b == 0), "{p:?}");
        assert_eq!(c.mem.bytes[base + n], 0xAA, "{p:?}");
        assert_eq!(c.mem.bytes[base - 1], 0xAA, "{p:?}");
    }
}

#[test]
fn mfocrf_is_mfcr_on_the_750() {
    let mfocrf_cr4 = 0x7c70_8026;
    for (p, want) in [
        (Profile::Xenon, 0x0000_a000u64),
        (Profile::Gekko, 0x8000_a000),
    ] {
        let mut c = Cpu::new(p);
        c.st.regs[regs::cr(0).index()] = 1;
        for (i, b) in [1u8, 0, 1, 0].iter().enumerate() {
            c.st.regs[regs::cr(16 + i as u8).index()] = u128::from(*b);
        }
        c.run(&[mfocrf_cr4]).expect("mfocrf");
        assert_eq!(c.gpr(3), want, "{p:?}");
    }
}

#[test]
fn a_conditional_return_falls_through_to_the_next_instruction() {
    let opts = relift_cpu_ppc::Options::new(Profile::Gekko);
    let b = relift_cpu_ppc::lift_word(0x4D82_0020, PC, &opts)
        .expect("beqlr")
        .block;
    assert_eq!(b.exit.flow, Flow::Return, "beqlr is a return");
    let ft = b.fall_through().expect("a conditional return");
    assert_eq!(ft.addr, PC + 4);
    assert!(!ft.when, "the return is taken when CR0.EQ is set");
    let blr = relift_cpu_ppc::lift_word(0x4E80_0020, PC, &opts)
        .expect("blr")
        .block;
    assert_eq!(blr.exit.flow, Flow::Return);
    assert!(blr.fall_through().is_none(), "blr always returns");
    let mut c = Cpu::new(Profile::Gekko);
    c.st.regs[regs::LR.index()] = 0x4000;
    c.st.regs[regs::cr(2).index()] = 1;
    assert_eq!(c.run(&[0x4D82_0020]).expect("taken").0, 0x4000);
    c.st.regs[regs::cr(2).index()] = 0;
    assert_eq!(c.run(&[0x4D82_0020]).expect("not taken").0, PC + 4);
}

#[test]
fn sc_is_a_trap() {
    let mut c = Cpu::new(Profile::Gekko);
    let (next, flow) = c.run(&[0x4400_0002]).expect("sc");
    assert_eq!(
        (next, flow),
        (PC + 4, Flow::Trap(relift_cpu_ppc::lift::SC_TRAP))
    );
    assert_eq!(
        c.st.regs[regs::PC.index()],
        u128::from(PC + 4),
        "sc gives the runtime its resume address"
    );
}

const fn string_x(xo: u32, r: u32, ra: u32, rb: u32) -> u32 {
    (31 << 26) | (r << 21) | (ra << 16) | (rb << 11) | (xo << 1)
}

/// `lswx` and `stswx` (Book I 3.3.5): the byte count is XER[25:31], bytes
/// fill registers from the high byte, the last register's low bytes are
/// zeroed, later registers keep their value, the register number wraps
/// from r31 to r0, a zero count moves nothing.
#[test]
fn lswx_and_stswx_move_the_xer_byte_count() {
    let lswx = string_x(533, 5, 3, 4);
    let stswx = string_x(661, 5, 3, 4);
    for p in [Profile::Gekko, Profile::Broadway] {
        let mut c = Cpu::new(p);
        c.mem.bytes[0x100..0x108].copy_from_slice(&[1, 2, 3, 4, 5, 6, 7, 8]);
        c.set_gpr(3, 0xF0);
        c.set_gpr(4, 0x10);
        c.set_gpr(5, 0xAAAA_AAAA);
        c.set_gpr(6, 0xBBBB_BBBB);
        c.set_gpr(7, 0xCCCC_CCCC);
        c.st.regs[regs::XERBC.index()] = 6;
        c.run(&[lswx]).expect("lswx");
        assert_eq!(c.gpr(5), 0x0102_0304, "{p:?}");
        assert_eq!(c.gpr(6), 0x0506_0000, "{p:?}");
        assert_eq!(c.gpr(7), 0xCCCC_CCCC, "{p:?}");
        // A count of a whole number of words, and a count of zero.
        c.st.regs[regs::XERBC.index()] = 8;
        c.run(&[lswx]).expect("lswx");
        assert_eq!((c.gpr(6), c.gpr(7)), (0x0506_0708, 0xCCCC_CCCC), "{p:?}");
        c.st.regs[regs::XERBC.index()] = 0;
        c.set_gpr(5, 0x1111_1111);
        c.run(&[lswx]).expect("lswx");
        assert_eq!(c.gpr(5), 0x1111_1111, "{p:?}");
        // The register number wraps: r31 then r0.
        let mut c = Cpu::new(p);
        c.mem.bytes[0x100..0x108].copy_from_slice(&[1, 2, 3, 4, 5, 6, 7, 8]);
        c.set_gpr(3, 0x100);
        c.set_gpr(4, 0);
        c.st.regs[regs::XERBC.index()] = 5;
        c.run(&[string_x(533, 31, 3, 4)]).expect("lswx r31");
        assert_eq!((c.gpr(31), c.gpr(0)), (0x0102_0304, 0x0500_0000), "{p:?}");
        // stswx writes exactly the count of bytes.
        let mut c = Cpu::new(p);
        c.mem.bytes[0x200..0x210].fill(0xEE);
        c.set_gpr(3, 0x1F0);
        c.set_gpr(4, 0x10);
        c.set_gpr(5, 0x0102_0304);
        c.set_gpr(6, 0x0506_0708);
        c.st.regs[regs::XERBC.index()] = 6;
        c.run(&[stswx]).expect("stswx");
        assert_eq!(
            c.mem.bytes[0x200..0x208],
            [1, 2, 3, 4, 5, 6, 0xEE, 0xEE],
            "{p:?}"
        );
        // RA = 0 is the value zero.
        let mut c = Cpu::new(p);
        c.set_gpr(4, 0x300);
        c.set_gpr(5, 0x0A0B_0C0D);
        c.st.regs[regs::XERBC.index()] = 3;
        c.run(&[string_x(661, 5, 0, 4)]).expect("stswx ra0");
        assert_eq!(c.mem.bytes[0x300..0x304], [0x0A, 0x0B, 0x0C, 0], "{p:?}");
    }
}
