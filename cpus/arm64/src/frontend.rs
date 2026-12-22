//! The A64 [`Frontend`]: lifting through [`crate::lift`] and the A64 half of
//! the lifted-code ABI (`runtime/cpus/arm64/include/relift/arm64/abi.h`).

use relift_guest::{
    Frontend, Home, IntrinsicSig, LiftFailure, Module, ReturnLink, SectionKind, WasmIntrinsic,
};
use relift_ir::{Block, CryptoOp, Flow, FpOp, FpRound, Reg, RegFile, Width};

use crate::cpu::Cpu;
use crate::lift::{self, sail, system};
use crate::regs;

/// `CTR_EL0`, `RL_CTR_EL0` in `abi.h`.
const CTR_EL0: u128 = 0x8444_c004;
/// `DCZID_EL0`, `RL_DCZID_EL0` in `abi.h`.
const DCZID_EL0: u128 = 0x4;
/// The `DC ZVA` block size, `RL_DC_ZVA_BYTES` in `abi.h`.
const DC_ZVA_BYTES: u32 = 64;

/// An [`IntrinsicSig`].
const fn sig(name: &'static str, args: usize, result: bool) -> IntrinsicSig {
    IntrinsicSig { name, args, result }
}

/// Every intrinsic an A64 block may call.
static INTRINSICS: &[IntrinsicSig] = &[
    sig(system::CNTPCT, 0, true),
    sig(system::CNTFRQ, 0, true),
    sig(system::CTR, 0, true),
    sig(system::DCZID, 0, true),
    sig(system::DC_ZVA, 1, false),
    sig(system::CACHE_MAINT, 1, false),
    sig(system::WFE, 0, false),
    sig(system::SEV, 0, false),
    sig(system::BTI_FAULT, 3, true),
    sig(system::SVC_SITE, 1, false),
    sig(system::MRS_FPSR, 1, true),
    sig(system::MSR_FPSR, 0, false),
    sig(system::MSR_FPCR, 1, false),
    sig(system::FP_RAISE, 1, false),
    sig(lift::sm4::SBOX, 1, true),
    sig("arm64.vfaddp32x2", 3, true),
    sig("arm64.vfaddp32x4", 3, true),
    sig("arm64.vfaddp64x2", 3, true),
    sig("arm64.vfadd32x4", 3, true),
    sig("arm64.vfsub32x4", 3, true),
    sig("arm64.vfmul32x4", 3, true),
    sig("arm64.vfdiv32x4", 3, true),
    sig("arm64.vfmuladd32x4", 4, true),
    sig("arm64.vfadd64x2", 3, true),
    sig("arm64.vfsub64x2", 3, true),
    sig("arm64.vfmul64x2", 3, true),
    sig("arm64.aese", 2, true),
    sig("arm64.aesd", 2, true),
    sig("arm64.aesmc", 1, true),
    sig("arm64.aesimc", 1, true),
    sig("arm64.pmull64", 2, true),
    sig("arm64.sha1c", 3, true),
    sig("arm64.sha1p", 3, true),
    sig("arm64.sha1m", 3, true),
    sig("arm64.sha1h", 1, true),
    sig("arm64.sha1su0", 3, true),
    sig("arm64.sha1su1", 2, true),
    sig("arm64.sha256h", 3, true),
    sig("arm64.sha256h2", 3, true),
    sig("arm64.sha256su0", 2, true),
    sig("arm64.sha256su1", 3, true),
    sig("arm64.sha512h", 3, true),
    sig("arm64.sha512h2", 3, true),
    sig("arm64.sha512su0", 2, true),
    sig("arm64.sha512su1", 3, true),
    sig("arm64.sm3partw1", 3, true),
    sig("arm64.sm3partw2", 3, true),
    sig("arm64.sm3ss1", 3, true),
    sig("arm64.sm3tt1a", 4, true),
    sig("arm64.sm3tt1b", 4, true),
    sig("arm64.sm3tt2a", 4, true),
    sig("arm64.sm3tt2b", 4, true),
    sig("arm64.sm4e", 2, true),
    sig("arm64.sm4ekey", 2, true),
];

/// The A64 frontend for the CPU `cpu` (the guest's CPU, which the guest
/// picks per program).
#[derive(Clone, Copy, Debug)]
pub struct Arm64 {
    /// The CPU: the decoder refuses words of encodings it lacks and
    /// templates take its branch of feature and address-layout tests.
    pub cpu: Cpu,
}

impl Frontend for Arm64 {
    fn granule(&self) -> u64 {
        4
    }

    fn analysis_intrinsic(&self, name: &'static str, args: &[u128]) -> Option<u128> {
        relift_ir::interp::Intrinsics::call(&mut crate::lift::system::InterpIntrinsics, name, args)
            .ok()
    }

    fn regs(&self) -> RegFile {
        regs::regs()
    }

    fn stack_pointer(&self) -> Option<Reg> {
        Some(regs::SP)
    }

    fn link_register(&self) -> Option<Reg> {
        Some(regs::x(30))
    }

    fn pad_resume(&self) -> Option<&'static str> {
        Some("rl_pad_resume")
    }

    fn preserved(&self) -> Vec<Reg> {
        (19..=29).map(regs::x).chain([regs::SP]).collect()
    }

    fn callee_saved(&self) -> Vec<Reg> {
        self.preserved()
    }

    fn lift(&self, bytes: &[u8], pc: u64) -> Result<Block, LiftFailure> {
        let Some(w) = bytes.get(..4) else {
            return Err(LiftFailure {
                insn: 0,
                message: "past the end of the image".into(),
            });
        };
        let word = u32::from_le_bytes([w[0], w[1], w[2], w[3]]);
        if self.undefined_word(bytes).is_some() {
            return Ok(system::undefined(pc));
        }
        let mut block = lift::lift_for_emit(word, pc, &self.cpu).map_err(|e| LiftFailure {
            insn: u64::from(word),
            message: e.to_string(),
        })?;
        if word == 0x9400_0002 && crate::literal::captures_pc(bytes) {
            block.exit.flow = Flow::Jump;
        }
        Ok(block)
    }

    fn lift_in_module(&self, module: &Module, pc: u64) -> Result<Block, LiftFailure> {
        let bytes = module.bytes_at(pc).unwrap_or(&[]);
        if !bytes.starts_with(&0x9400_0002_u32.to_le_bytes()) {
            return self.lift(bytes, pc);
        }
        let available = module.sections.iter().find_map(|s| {
            if s.kind != SectionKind::Code {
                return None;
            }
            let left = s.size.checked_sub(pc.checked_sub(s.addr)?)?;
            usize::try_from(left).ok().filter(|&n| n != 0)
        });
        self.lift(&bytes[..bytes.len().min(available.unwrap_or(4))], pc)
    }

    fn abi_headers(&self) -> &'static [&'static str] {
        &[
            "relift/arm64/abi.h",
            "relift/arm64/fp_slow.h",
            "relift/arm64/fp16.h",
            "relift/arm64/crypto.h",
            "relift/arm64/pac.h",
        ]
    }

    fn home(&self, reg: Reg) -> Home {
        let i = reg.index();
        match i {
            0..=30 => Home::Field(format!("c->x[{i}]")),
            31 => Home::Field("c->sp".into()),
            32..=35 => Home::Field(format!("c->nzcv[{}]", i - 32)),
            36..=67 => Home::Field(format!("c->v[{}].q", i - 36)),
            _ if reg == regs::FPCR => Home::Field("c->fpcr".into()),
            _ if reg == regs::FPSR => Home::Field("c->fpsr".into()),
            _ if reg == regs::TPIDR_EL0 => Home::Field("c->tpidr_el0".into()),
            _ if reg == regs::FP_FLAGS => Home::Field("RL_FP_FLAGS_ON".into()),
            73..=82 => Home::Field(format!("rl_pac_keys[{}]", i - 73)),
            _ if reg == regs::DIT => Home::Field("c->dit".into()),
            _ => Home::Field("c->tpidrro_el0".into()),
        }
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        let arg = |i: usize| args.get(i).cloned().unwrap_or_default();
        Some(match name {
            system::CNTPCT => "rl_mrs_cntpct(c)".into(),
            system::CNTFRQ => "rl_mrs_cntfrq_el0()".into(),
            system::CTR => "rl_mrs_ctr_el0()".into(),
            system::DCZID => "rl_mrs_dczid_el0()".into(),
            system::DC_ZVA => format!("rl_dc_zva(mem, {})", arg(0)),
            system::CACHE_MAINT => format!("rl_cache_maint({})", arg(0)),
            system::WFE => "rl_wfe(c)".into(),
            system::SEV => "rl_sev()".into(),
            system::BTI_FAULT => format!("rl_bti_fault(mem, {}, {}, {})", arg(0), arg(1), arg(2)),
            system::SVC_SITE => format!("rl_svc_site(c, {})", arg(0)),
            system::MRS_FPSR => format!("rl_mrs_fpsr_flags({})", arg(0)),
            system::MSR_FPSR => "rl_msr_fpsr_flags()".into(),
            system::MSR_FPCR => format!("rl_msr_fpcr_mode({})", arg(0)),
            system::FP_RAISE => format!("rl_fp_raise({})", arg(0)),
            lift::sm4::SBOX => format!("rl_sm4_sbox((uint8_t)({}))", arg(0)),
            _ => return lift::native::c_call(name, args),
        })
    }

    fn intrinsic_store(&self, name: &str) -> Option<(usize, u32)> {
        // DC ZVA zeroes the aligned block holding its address, which never
        // crosses a page: the address's page is the page it writes.
        (name == system::DC_ZVA).then_some((0, 1))
    }

    fn wasm_intrinsic(&self, name: &str) -> Option<WasmIntrinsic> {
        Some(match name {
            system::CNTPCT | system::CNTFRQ | system::WFE => WasmIntrinsic::Import,
            system::CTR => WasmIntrinsic::Const(CTR_EL0),
            system::BTI_FAULT => WasmIntrinsic::Const(0),
            system::DCZID => WasmIntrinsic::Const(DCZID_EL0),
            system::DC_ZVA => WasmIntrinsic::ZeroBlock(DC_ZVA_BYTES),
            system::CACHE_MAINT | system::SEV | system::SVC_SITE | system::MSR_FPCR => {
                WasmIntrinsic::Nop
            }
            lift::sm4::SBOX => WasmIntrinsic::Import,
            _ => return None,
        })
    }

    fn unreachable_trap(&self, code: u32) -> bool {
        code & system::TRAP_BRK != 0 || code == system::TRAP_UNDEF
    }

    fn undefined_word(&self, bytes: &[u8]) -> Option<u64> {
        let w = bytes.get(..4)?;
        let word = u32::from_le_bytes([w[0], w[1], w[2], w[3]]);
        match crate::decode::decode_for(word, &self.cpu.features) {
            None => Some(u64::from(word)),
            Some(i) if i.encoding == crate::decode::Encoding::UDF_only_perm_undef => {
                Some(u64::from(word))
            }
            Some(_) => None,
        }
    }

    fn unreachable_insn(&self, failure: &LiftFailure) -> bool {
        // UDF #imm16: the top 16 bits zero, refused as UNDEFINED (not a read
        // past the image, which also reports a zero word)
        failure.insn >> 16 == 0 && failure.message.starts_with("UDF")
    }

    fn trap(&self, code: u32) -> String {
        if code == system::TRAP_UNDEF {
            return "rl_undefined_trap(c, mem)".into();
        }
        if code & crate::lift::system::TRAP_BRK != 0 {
            return format!(
                "rl_brk(c, mem, {:#x}u)",
                code & !crate::lift::system::TRAP_BRK
            );
        }
        format!("rl_svc(c, mem, {code:#x}u)")
    }

    fn undefined(&self, pc: u64, insn: u64) -> String {
        format!("rl_undefined(c, mem, UINT64_C({pc:#x}), {insn:#x}u)")
    }

    fn monitor(&self) -> &'static str {
        "&c->excl"
    }

    fn preempt_clock(&self) -> Option<&'static str> {
        Some("c->time")
    }

    fn return_link(&self) -> Option<ReturnLink> {
        Some(ReturnLink {
            elsewhere: "rl_arm64_ret_elsewhere",
            host_deep: None,
        })
    }

    fn fp(
        &self,
        op: FpOp,
        from: Width,
        to: Width,
        args: &[String],
        reg: &dyn Fn(Reg) -> String,
    ) -> Option<String> {
        let fpcr = reg(regs::FPCR);
        let (f, t) = (from.bits(), to.bits());
        let arg = |i: usize| args.get(i).cloned().unwrap_or_default();
        // The binary16 helpers take over when the operation's floating-point
        // format is half precision: the source of a conversion to an
        // integer, the result of one from an integer, either side of a
        // format conversion. An integer side of 16 bits is not.
        let half_fmt = match op {
            FpOp::ToSInt(_) | FpOp::ToUInt(_) => f == 16,
            FpOp::FromSInt | FpOp::FromUInt => t == 16,
            FpOp::Convert => f == 16 || t == 16,
            _ => t == 16,
        };
        if half_fmt {
            return half(op, f, t, &arg);
        }
        Some(match op {
            FpOp::Add | FpOp::Sub | FpOp::Mul | FpOp::Div => {
                // The inline host operation with its NaN and (in programs
                // that produce FPSR flags) tininess fix-ups, abi.h.
                let name = match op {
                    FpOp::Add => "add",
                    FpOp::Sub => "sub",
                    FpOp::Mul => "mul",
                    _ => "div",
                };
                format!("rl_f{name}{t}({}, {}, {fpcr}, 0)", arg(0), arg(1))
            }
            FpOp::Sqrt => format!("rl_fsqrt{t}({}, {fpcr}, 0)", arg(0)),
            FpOp::MulAdd => format!(
                "rl_fmuladd{t}({}, {}, {}, {fpcr}, 0)",
                arg(2),
                arg(0),
                arg(1)
            ),
            FpOp::RoundInt(r) => {
                format!("rl_fp{t}_round_int({}, {}, 0, {fpcr}, 0)", arg(0), rmode(r))
            }
            FpOp::ToSInt(r) | FpOp::ToUInt(r) => format!(
                "rl_ftoint({}, {f}, {t}, {}, {}, {fpcr}, 0)",
                arg(0),
                u8::from(matches!(op, FpOp::ToUInt(_))),
                rmode(r)
            ),
            FpOp::FromSInt | FpOp::FromUInt => format!(
                "rl_inttof({}, {f}, {t}, {}, RL_RM_FPCR, {fpcr}, 0)",
                arg(0),
                u8::from(op == FpOp::FromUInt)
            ),
            FpOp::Convert => format!("rl_fcvt({}, {f}, {t}, RL_RM_FPCR, {fpcr}, 0)", arg(0)),
            FpOp::Neg | FpOp::Abs => return None,
        })
    }

    fn pac(&self, args: [&str; 4]) -> Option<String> {
        let [d, m, k0, k1] = args;
        Some(format!("rl_pac({d}, {m}, {k0}, {k1})"))
    }

    fn crypto(&self, op: CryptoOp, arg: &str) -> Option<String> {
        Some(match op {
            CryptoOp::AesSubBytes => format!("rl_aes_subbytes({arg})"),
            CryptoOp::AesInvSubBytes => format!("rl_aes_invsubbytes({arg})"),
            CryptoOp::AesMixColumns => format!("rl_aesmc({arg})"),
            CryptoOp::AesInvMixColumns => format!("rl_aesimc({arg})"),
        })
    }

    fn fp_state(&self) -> Vec<Reg> {
        vec![regs::FPCR]
    }

    fn guard_state(&self, code: u32) -> Option<Reg> {
        match code {
            sail::SLOW_FPCR => Some(regs::FPCR),
            sail::SLOW_FLAGS => Some(regs::FP_FLAGS),
            _ => None,
        }
    }

    fn guard_flag(&self, r: Reg, value: &str) -> String {
        if r == regs::FPCR {
            format!("RL_FPCR_GUARD({value})")
        } else {
            format!("{value} != 0")
        }
    }

    fn intrinsic_list(&self) -> &'static [IntrinsicSig] {
        INTRINSICS
    }

    fn guard_slow(&self, code: u32, pc: u64, insn: u64) -> Option<String> {
        match code {
            sail::SLOW_FPCR | sail::SLOW_FPCR_FZ | sail::SLOW_FLAGS => {
                Some(format!("rl_fp_slow(c, mem, UINT64_C({pc:#x}), {insn:#x}u)"))
            }
            sail::SLOW_ALIGN => Some(format!(
                "rl_align_fault(c, mem, UINT64_C({pc:#x}), {insn:#x}u)"
            )),
            sail::SLOW_BTI => Some(format!(
                "rl_bti_stop(c, mem, UINT64_C({pc:#x}), {insn:#x}u)"
            )),
            sail::SLOW_PAC => Some(format!(
                "rl_pac_fault(c, mem, UINT64_C({pc:#x}), {insn:#x}u)"
            )),
            _ => None,
        }
    }
}

/// A half-precision operation (an operand or the result binary16) as a call
/// to `relift/arm64/fp16.h`. Only the fast path: a block with FP starts with
/// the FPCR guard, so these run with FPCR zero.
fn half(op: FpOp, f: u32, t: u32, arg: &dyn Fn(usize) -> String) -> Option<String> {
    Some(match op {
        FpOp::Add => format!("rl_fp16_add({}, {})", arg(0), arg(1)),
        FpOp::Sub => format!("rl_fp16_sub({}, {})", arg(0), arg(1)),
        FpOp::Mul => format!("rl_fp16_mul({}, {})", arg(0), arg(1)),
        FpOp::Div => format!("rl_fp16_div({}, {})", arg(0), arg(1)),
        FpOp::Sqrt => format!("rl_fp16_sqrt({})", arg(0)),
        FpOp::MulAdd => format!("rl_fp16_muladd({}, {}, {})", arg(0), arg(1), arg(2)),
        FpOp::RoundInt(r) => format!("rl_fp16_round_int({}, {})", arg(0), rmode(r)),
        FpOp::ToSInt(r) | FpOp::ToUInt(r) => format!(
            "rl_fp16_to_int({}, {t}, {}, {})",
            arg(0),
            u8::from(matches!(op, FpOp::ToUInt(_))),
            rmode(r)
        ),
        FpOp::FromSInt | FpOp::FromUInt => format!(
            "rl_fp16_from_int((uint64_t)({}), {f}, {})",
            arg(0),
            u8::from(op == FpOp::FromUInt)
        ),
        FpOp::Convert => match (f, t) {
            (16, 32) => format!("rl_fp16_to_f32({})", arg(0)),
            (16, 64) => format!("rl_fp16_to_f64({})", arg(0)),
            (32, 16) => format!("rl_fp16_from_f32({})", arg(0)),
            (64, 16) => format!("rl_fp16_from_f64({})", arg(0)),
            _ => arg(0),
        },
        FpOp::Neg | FpOp::Abs => return None,
    })
}

/// The runtime's `enum rl_rmode` value for an IR rounding direction.
fn rmode(r: FpRound) -> &'static str {
    match r {
        FpRound::TiesEven => "RL_RM_NEAREST",
        FpRound::Ceil => "RL_RM_POSINF",
        FpRound::Floor => "RL_RM_NEGINF",
        FpRound::Zero => "RL_RM_ZERO",
        FpRound::TiesAway => "RL_RM_AWAY",
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::cpu::Va;
    use crate::decode::Features;
    use relift_ir::Next;

    const ARM64: Arm64 = Arm64 {
        cpu: Cpu::new(Features::ALL, Va::BITS39),
    };

    #[test]
    fn homes_follow_the_context_layout() {
        let f = ARM64;
        assert_eq!(f.home(regs::x(30)), Home::Field("c->x[30]".into()));
        assert_eq!(f.home(regs::SP), Home::Field("c->sp".into()));
        assert_eq!(f.home(regs::V), Home::Field("c->nzcv[3]".into()));
        assert_eq!(f.home(regs::vreg(31)), Home::Field("c->v[31].q".into()));
        assert_eq!(
            f.home(regs::TPIDRRO_EL0),
            Home::Field("c->tpidrro_el0".into())
        );
        assert_eq!(
            f.home(regs::PacKey::GA.reg(false)),
            Home::Field("rl_pac_keys[9]".into())
        );
        assert_eq!(f.home(regs::DIT), Home::Field("c->dit".into()));
        assert_eq!(f.regs().len(), 84);
    }

    #[test]
    fn the_counter_rate_is_read_at_run_time() {
        let f = ARM64;
        assert_eq!(
            f.intrinsic(system::CNTFRQ, &[]).as_deref(),
            Some("rl_mrs_cntfrq_el0()")
        );
        assert_eq!(
            f.wasm_intrinsic(system::CNTFRQ),
            Some(WasmIntrinsic::Import)
        );
        assert_eq!(
            f.wasm_intrinsic(system::CNTPCT),
            Some(WasmIntrinsic::Import)
        );
    }

    #[test]
    fn wasm_intrinsics_match_the_c_header() {
        let h = include_str!("../../../runtime/cpus/arm64/include/relift/arm64/abi.h");
        let define = |name: &str| -> u128 {
            let line = h
                .lines()
                .find(|l| l.starts_with(&format!("#define {name} ")))
                .unwrap_or_else(|| panic!("abi.h defines {name}"));
            let v = line[format!("#define {name} ").len()..]
                .trim()
                .trim_end_matches('u');
            match v.strip_prefix("0x") {
                Some(hex) => u128::from_str_radix(hex, 16).expect("hex"),
                None => v.parse().expect("decimal"),
            }
        };
        assert_eq!(19_200_000, define("RL_CNTFRQ"));
        assert_eq!(
            u128::from(crate::lift::system::TRAP_BRK),
            define("RL_TRAP_BRK")
        );
        assert_eq!(
            u128::from(crate::lift::system::TRAP_UNDEF),
            define("RL_TRAP_UNDEF")
        );
        assert_eq!(u128::from(sail::SLOW_FPCR), define("RL_SLOW_FPCR"));
        assert_eq!(u128::from(sail::SLOW_FLAGS), define("RL_SLOW_FLAGS"));
        assert_eq!(u128::from(sail::SLOW_ALIGN), define("RL_SLOW_ALIGN"));
        let f = ARM64;
        assert!(
            f.trap(crate::lift::system::TRAP_BRK | 7)
                .starts_with("rl_brk(c, mem, 0x7u")
        );
        assert!(f.trap(0).starts_with("rl_svc(c, mem, 0x0u"));
        for (code, call) in [
            (sail::SLOW_FPCR, "rl_fp_slow("),
            (sail::SLOW_FLAGS, "rl_fp_slow("),
            (sail::SLOW_ALIGN, "rl_align_fault("),
        ] {
            assert!(
                f.guard_slow(code, 4, 5)
                    .is_some_and(|e| e.starts_with(call)),
                "rl_rtcode_slow in arm64.c calls {call} for {code:#x}"
            );
        }
        assert_eq!(CTR_EL0, define("RL_CTR_EL0"));
        assert_eq!(DCZID_EL0, define("RL_DCZID_EL0"));
        assert_eq!(u128::from(DC_ZVA_BYTES), define("RL_DC_ZVA_BYTES"));
        assert_eq!(4u128 << (DCZID_EL0 & 0xf), u128::from(DC_ZVA_BYTES));
        let f = ARM64;
        for name in [
            system::CNTPCT,
            system::CNTFRQ,
            system::CTR,
            system::DCZID,
            system::DC_ZVA,
            system::CACHE_MAINT,
            system::WFE,
            system::SEV,
            system::SVC_SITE,
            system::MSR_FPCR,
            lift::sm4::SBOX,
        ] {
            assert!(f.intrinsic(name, &["a".into()]).is_some(), "{name} in C");
            assert!(f.wasm_intrinsic(name).is_some(), "{name} in wasm");
        }
        assert_eq!(f.wasm_intrinsic("arm64.none"), None);
    }

    /// `brk` and `udf` are the compiler's unreachable markers; `svc` (a
    /// system call) and a read past the image are not.
    #[test]
    fn brk_and_udf_mark_unreachable_code_and_svc_does_not() {
        let f = ARM64;
        assert!(f.unreachable_trap(crate::lift::system::TRAP_BRK | 0x3e8));
        assert!(f.unreachable_trap(crate::lift::system::TRAP_UNDEF));
        assert!(!f.unreachable_trap(0x80));
        let past = f.lift(&[], 0x1000).expect_err("past the image");
        assert!(!f.unreachable_insn(&past));
        let nop = f.lift(&0xd503_201fu32.to_le_bytes(), 0x1000);
        assert!(nop.is_ok());
    }

    /// `udf #imm` and every unallocated word raise the undefined-instruction
    /// exception on hardware: they lift to its trap, which resumes at the
    /// instruction itself, and are named as such; other words are not.
    #[test]
    fn udf_and_unallocated_words_lift_to_the_undefined_instruction_trap() {
        let f = ARM64;
        for word in [0u32, 0x0000_3298, 0xe7ff_defe, 0xffff_ffb4] {
            let b = f
                .lift(&word.to_le_bytes(), 0x1000)
                .unwrap_or_else(|e| panic!("{word:#x}: {}", e.message));
            assert_eq!(b.exit.flow, Flow::Trap(crate::lift::system::TRAP_UNDEF));
            assert_eq!(b.exit.next, Next::Const(0x1000));
            assert_eq!(f.undefined_word(&word.to_le_bytes()), Some(u64::from(word)));
        }
        assert!(
            f.trap(crate::lift::system::TRAP_UNDEF)
                .starts_with("rl_undefined_trap(c, mem")
        );
        for word in [0xd503_201fu32, 0xd400_0001, 0xd420_0020] {
            assert_eq!(f.undefined_word(&word.to_le_bytes()), None, "{word:#x}");
        }
        assert_eq!(f.undefined_word(&[]), None);
    }

    #[test]
    fn every_intrinsic_is_listed_once_with_c() {
        let f = ARM64;
        let listed: std::collections::BTreeSet<&str> =
            f.intrinsic_list().iter().map(|s| s.name).collect();
        assert_eq!(listed.len(), f.intrinsic_list().len());
        for e in crate::decode::Encoding::all() {
            if let Some(name) = lift::native::intrinsic_name(e) {
                assert!(listed.contains(name), "{name} is not listed");
            }
        }
        for s in f.intrinsic_list() {
            let args: Vec<String> = (0..s.args).map(|i| format!("a{i}")).collect();
            let c = f
                .intrinsic(s.name, &args)
                .unwrap_or_else(|| panic!("{} has no C", s.name));
            for a in &args {
                assert!(c.contains(a.as_str()), "{} does not use {a}: {c}", s.name);
            }
        }
    }

    #[test]
    fn lifts_and_reports_failures() {
        let f = ARM64;
        assert!(f.lift(&0xd503_201fu32.to_le_bytes(), 0x100).is_ok());
        let ldp = 0xa9c0_0420u32;
        let e = f
            .lift(&ldp.to_le_bytes(), 0x100)
            .expect_err("ldp x0, x1, [x1, #0]!");
        assert_eq!(e.insn, u64::from(ldp));
        assert!(f.lift(&[0, 0], 0x100).is_err());
    }

    #[test]
    fn the_fpcr_guard_is_hoisted_and_has_a_slow_path() {
        let f = ARM64;
        assert_eq!(f.guard_state(sail::SLOW_FPCR), Some(regs::FPCR));
        assert_eq!(
            f.guard_slow(sail::SLOW_FPCR, 0x40, 0x1e602820).as_deref(),
            Some("rl_fp_slow(c, mem, UINT64_C(0x40), 0x1e602820u)")
        );
        assert_eq!(
            f.guard_slow(sail::SLOW_ALIGN, 0x40, 0xb829_0108).as_deref(),
            Some("rl_align_fault(c, mem, UINT64_C(0x40), 0xb8290108u)")
        );
        assert_eq!(
            f.guard_slow(sail::SLOW_PAC, 0x40, 0xd71f_0a41).as_deref(),
            Some("rl_pac_fault(c, mem, UINT64_C(0x40), 0xd71f0a41u)")
        );
        assert_eq!(f.guard_slow(1, 0x40, 0), None);
        assert_eq!(f.guard_flag(regs::FPCR, "r68"), "RL_FPCR_GUARD(r68)");
        assert_eq!(f.guard_flag(regs::FP_FLAGS, "r72"), "r72 != 0");
    }

    #[test]
    fn fp_ops_take_the_fpcr_local() {
        let f = ARM64;
        let name = |r: Reg| format!("r{}", r.index());
        let args = ["a".to_string(), "b".to_string(), "c".to_string()];
        let add = f
            .fp(FpOp::Add, Width::W64, Width::W64, &args, &name)
            .expect("add");
        assert_eq!(add, "rl_fadd64(a, b, r68, 0)");
        let fma = f
            .fp(FpOp::MulAdd, Width::W32, Width::W32, &args, &name)
            .expect("fma");
        assert_eq!(fma, "rl_fmuladd32(c, a, b, r68, 0)");
        let sqrt = f
            .fp(FpOp::Sqrt, Width::W64, Width::W64, &args, &name)
            .expect("sqrt");
        assert_eq!(sqrt, "rl_fsqrt64(a, r68, 0)");
        let cvt = f
            .fp(
                FpOp::ToUInt(FpRound::Zero),
                Width::W64,
                Width::W32,
                &args,
                &name,
            )
            .expect("cvt");
        assert_eq!(cvt, "rl_ftoint(a, 64, 32, 1, RL_RM_ZERO, r68, 0)");
        let from = f
            .fp(FpOp::FromSInt, Width::W64, Width::W32, &args, &name)
            .expect("from");
        assert_eq!(from, "rl_inttof(a, 64, 32, 0, RL_RM_FPCR, r68, 0)");
        let narrow = f
            .fp(FpOp::Convert, Width::W64, Width::W32, &args, &name)
            .expect("narrow");
        assert_eq!(narrow, "rl_fcvt(a, 64, 32, RL_RM_FPCR, r68, 0)");
        assert!(
            f.fp(FpOp::Neg, Width::W32, Width::W32, &args, &name)
                .is_none()
        );
    }

    #[test]
    fn half_precision_and_cipher_steps_map_to_runtime_helpers() {
        let f = ARM64;
        let name = |r: Reg| format!("r{}", r.index());
        let args = ["a".to_string(), "b".to_string(), "c".to_string()];
        let fp = |op, from, to| f.fp(op, from, to, &args, &name).expect("maps");
        assert_eq!(fp(FpOp::Add, Width::W16, Width::W16), "rl_fp16_add(a, b)");
        assert_eq!(
            fp(FpOp::MulAdd, Width::W16, Width::W16),
            "rl_fp16_muladd(a, b, c)"
        );
        assert_eq!(
            fp(FpOp::Convert, Width::W16, Width::W64),
            "rl_fp16_to_f64(a)"
        );
        assert_eq!(
            fp(FpOp::Convert, Width::W32, Width::W16),
            "rl_fp16_from_f32(a)"
        );
        assert_eq!(
            fp(FpOp::ToSInt(FpRound::Zero), Width::W16, Width::W32),
            "rl_fp16_to_int(a, 32, 0, RL_RM_ZERO)"
        );
        // A double to a 16-bit integer and a 16-bit integer to a double are
        // not half precision.
        assert_eq!(
            fp(FpOp::ToSInt(FpRound::TiesAway), Width::W64, Width::W16),
            "rl_ftoint(a, 64, 16, 0, RL_RM_AWAY, r1, 0)".replace("r1", &name(regs::FPCR))
        );
        assert_eq!(
            fp(FpOp::FromUInt, Width::W16, Width::W64),
            "rl_inttof(a, 16, 64, 1, RL_RM_FPCR, r1, 0)".replace("r1", &name(regs::FPCR))
        );
        assert_eq!(
            f.crypto(CryptoOp::AesMixColumns, "x").as_deref(),
            Some("rl_aesmc(x)")
        );
    }

    #[test]
    fn crypto_instructions_lift_to_one_intrinsic() {
        let f = Arm64 {
            cpu: Cpu::new(Features::CORTEX_A57, Va::BITS39),
        };
        let aese = 0x4e28_4820u32.to_le_bytes();
        let b = f.lift(&aese, 0x1000).expect("lifts");
        let calls: Vec<&str> = b
            .insts
            .iter()
            .filter_map(|i| match &i.op {
                relift_ir::Op::Intrinsic(call) => Some(call.name),
                _ => None,
            })
            .collect();
        assert_eq!(calls, ["arm64.aese"]);
        let c = f.intrinsic("arm64.aese", &["d".into(), "n".into()]);
        assert_eq!(c.as_deref(), Some("rl_aese(d, n)"));
        let v80 = Arm64 {
            cpu: Cpu::new(Features::ARMV8_0, Va::BITS39),
        };
        let b = v80.lift(&aese, 0x1000).expect("lifts as the CPU runs it");
        assert_eq!(b.exit.flow, Flow::Trap(system::TRAP_UNDEF));
    }
}
