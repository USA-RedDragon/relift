//! The PowerPC [`Frontend`]: lifting through [`crate::lift::lift`] and the
//! context layout of `runtime/cpus/ppc` (`relift/ppc/abi.h`).
//!
//! Every register slot of [`crate::regs`] is a field of the context: the
//! general registers `c->r[n]`, the condition register bits one byte each
//! `c->cr[i]`, LR, CTR, the XER fields, the floating-point registers
//! `c->f[n]` and their paired-single halves `c->ps1[n]`, FPSCR, the 750's
//! GQRs and HID2, and Xenon's vector registers `c->v[n]` with VSCR. Guest
//! memory holds the guest's own byte order: the emitter swaps every
//! big-endian access.

use relift_guest::{Frontend, Home, IntrinsicSig, LiftFailure, ReturnLink};
use relift_ir::{Block, FpOp, Reg, RegFile, Width};

use crate::lift::{
    ALIGNMENT, FP_UNAVAILABLE, FP_UNKNOWN, ILLEGAL, LOAD_IF, Options, STORE_IF, SUP, TIME_BASE,
    TRAP, lift,
};
use crate::{Profile, fpcore, regs};

/// The intrinsics the lifted blocks call.
const INTRINSICS: &[IntrinsicSig] = &[
    IntrinsicSig {
        name: fpcore::FCORE,
        args: 5,
        result: true,
    },
    IntrinsicSig {
        name: TIME_BASE,
        args: 0,
        result: true,
    },
    IntrinsicSig {
        name: LOAD_IF,
        args: 3,
        result: true,
    },
    IntrinsicSig {
        name: STORE_IF,
        args: 4,
        result: false,
    },
    IntrinsicSig {
        name: SUP,
        args: 3,
        result: true,
    },
];

/// The PowerPC frontend for a profile and mode.
#[derive(Clone, Copy, Debug)]
pub struct Ppc {
    /// What lifting decodes for.
    pub opts: Options,
}

impl Ppc {
    /// The frontend of `profile` in 64-bit mode (`mode64`, only on a 64-bit
    /// implementation) or the profile's own.
    pub fn new(profile: Profile, mode64: bool) -> Ppc {
        Ppc {
            opts: Options {
                profile,
                mode64,
                supervisor: false,
            },
        }
    }

    /// The same frontend for privileged code (MSR[PR] = 0, a console's):
    /// the supervisor instructions lift.
    #[must_use]
    pub fn supervisor(mut self) -> Ppc {
        self.opts.supervisor = true;
        self
    }

    /// Emit the exception with the live instruction address for SRR0.
    /// A module's file offset is not a valid destination for rfi.
    pub fn guard_at(code: u32, pc: u64, insn: u64, base: Option<&str>) -> Option<String> {
        matches!(
            code,
            TRAP | FP_UNKNOWN | ILLEGAL | ALIGNMENT | FP_UNAVAILABLE
        )
        .then(|| {
            let pc = match base {
                Some(base) => format!("({base} + UINT64_C({pc:#x}))"),
                None => format!("UINT64_C({pc:#x})"),
            };
            format!("rl_ppc_guard_trap(c, mem, {code:#x}u, {pc}, UINT64_C({insn:#x}))")
        })
    }
}

impl Frontend for Ppc {
    fn granule(&self) -> u64 {
        4
    }

    fn regs(&self) -> RegFile {
        regs::regs()
    }

    fn address_bits(&self) -> u32 {
        if self.opts.mode64 { 64 } else { 32 }
    }

    fn stack_pointer(&self) -> Option<Reg> {
        Some(regs::gpr(1))
    }

    fn link_register(&self) -> Option<Reg> {
        Some(regs::LR)
    }

    fn preserved(&self) -> Vec<Reg> {
        (14..=31).map(regs::gpr).chain([regs::gpr(1)]).collect()
    }

    fn lift(&self, bytes: &[u8], pc: u64) -> Result<Block, LiftFailure> {
        let insn = bytes.get(..4).map_or(0, |w| {
            u64::from(u32::from_be_bytes([w[0], w[1], w[2], w[3]]))
        });
        lift(bytes, pc, &self.opts)
            .map(|l| l.block)
            .map_err(|e| LiftFailure {
                insn,
                message: e.to_string(),
            })
    }

    fn abi_headers(&self) -> &'static [&'static str] {
        &["relift/ppc/abi.h"]
    }

    fn home(&self, reg: Reg) -> Home {
        let i = reg.index();
        let at = |r: Reg| i - r.index();
        Home::Field(match reg {
            _ if i < 32 => format!("c->r[{i}]"),
            _ if (regs::cr(0).index()..regs::LR.index()).contains(&i) => {
                format!("c->cr[{}]", at(regs::cr(0)))
            }
            _ if (regs::fpr(0).index()..regs::FPSCR.index()).contains(&i) => {
                format!("c->f[{}]", at(regs::fpr(0)))
            }
            _ if (regs::ps1(0).index()..regs::gqr(0).index()).contains(&i) => {
                format!("c->ps1[{}]", at(regs::ps1(0)))
            }
            _ if (regs::gqr(0).index()..regs::HID2.index()).contains(&i) => {
                format!("c->gqr[{}]", at(regs::gqr(0)))
            }
            _ if (regs::vr(0).index()..regs::VSCR.index()).contains(&i) => {
                format!("c->v[{}]", at(regs::vr(0)))
            }
            _ if (regs::sr(0).index()..regs::spr(0).index()).contains(&i) => {
                format!("c->sr[{}]", at(regs::sr(0)))
            }
            _ if (regs::spr(0).index()..regs::VRSAVE.index()).contains(&i) => {
                format!("c->spr[{}]", at(regs::spr(0)))
            }
            _ => format!("c->{}", regs::DECLS[i].name),
        })
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        Some(match (name, args) {
            (fpcore::FCORE, [op, a, b, c, ctl]) => format!(
                "rl_ppc_fcore_inline((unsigned)({op}), (uint64_t)({a}), (uint64_t)({b}), (uint64_t)({c}), (unsigned)({ctl}))"
            ),
            (TIME_BASE, []) => "rl_ppc_timebase(c)".into(),
            (LOAD_IF, [g, a, n]) => {
                format!("rl_ppc_load_if(mem, (unsigned)({g}), (uint64_t)({a}), (unsigned)({n}))")
            }
            (SUP, [op, a, g]) => {
                format!("rl_ppc_sup(c, mem, (unsigned)({op}), (uint64_t)({a}), (unsigned)({g}))")
            }
            (STORE_IF, [g, a, v, n]) => format!(
                "rl_ppc_store_if(mem, (unsigned)({g}), (uint64_t)({a}), (rl_u128)({v}), (unsigned)({n}))"
            ),
            _ => return None,
        })
    }

    fn intrinsic_list(&self) -> &'static [IntrinsicSig] {
        INTRINSICS
    }

    fn trap(&self, code: u32) -> String {
        format!("rl_ppc_trap(c, mem, {code:#x}u)")
    }

    fn undefined(&self, pc: u64, insn: u64) -> String {
        format!("rl_undefined(c, mem, UINT64_C({pc:#x}), UINT64_C({insn:#x}))")
    }

    fn monitor(&self) -> &'static str {
        "&c->excl"
    }

    fn preempt_resume_fn(&self) -> &'static str {
        "rl_ppc_preempt_resume"
    }

    fn preempt_clock(&self) -> Option<&'static str> {
        Some("c->time")
    }

    fn return_link(&self) -> Option<ReturnLink> {
        Some(ReturnLink {
            elsewhere: "rl_ppc_ret_elsewhere",
            host_deep: None,
        })
    }

    fn fp(
        &self,
        _op: FpOp,
        _from: Width,
        _to: Width,
        _args: &[String],
        _reg: &dyn Fn(Reg) -> String,
    ) -> Option<String> {
        None
    }

    fn fp_state(&self) -> Vec<Reg> {
        Vec::new()
    }

    fn guard_state(&self, _code: u32) -> Option<Reg> {
        None
    }

    fn guard_slow(&self, code: u32, pc: u64, insn: u64) -> Option<String> {
        Self::guard_at(code, pc, insn, self.code_base())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn every_slot_has_a_context_field() {
        let f = Ppc::new(Profile::Xenon, false);
        let want = [
            (regs::gpr(31), "c->r[31]"),
            (regs::cr(7), "c->cr[7]"),
            (regs::LR, "c->lr"),
            (regs::XERBC, "c->xerbc"),
            (regs::fpr(2), "c->f[2]"),
            (regs::FPSCR, "c->fpscr"),
            (regs::ps1(5), "c->ps1[5]"),
            (regs::gqr(7), "c->gqr[7]"),
            (regs::HID2, "c->hid2"),
            (regs::vr(127), "c->v[127]"),
            (regs::VSCR, "c->vscr"),
            (regs::PC, "c->pc"),
            (regs::spr(regs::SPRS - 1), "c->spr[67]"),
            (regs::VRSAVE, "c->vrsave"),
        ];
        for (r, h) in want {
            assert_eq!(f.home(r), Home::Field(h.into()));
        }
        for i in 0..f.regs().len() {
            let Home::Field(h) = f.home(Reg(i as u16)) else {
                panic!("slot {i}");
            };
            assert!(h.starts_with("c->"), "{h}");
        }
    }

    #[test]
    fn every_intrinsic_has_c_and_words_are_big_endian() {
        let f = Ppc::new(Profile::Gekko, false);
        for s in f.intrinsic_list() {
            let args: Vec<String> = (0..s.args).map(|i| format!("a{i}")).collect();
            assert!(f.intrinsic(s.name, &args).is_some(), "{}", s.name);
        }
        let b = f.lift(&[0x38, 0x60, 0x00, 0x07], 0x1000).expect("li r3, 7");
        assert_eq!(b.len, 4);
        let e = f.lift(&[0, 0, 0, 0], 0x1000).expect_err("word 0");
        assert_eq!(e.insn, 0);
    }
}
