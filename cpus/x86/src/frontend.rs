//! The IA-32 [`Frontend`]: lifting through [`crate::lift`], and the context
//! layout of `runtime/cpus/x86` (`relift/x86/abi.h`).
//!
//! Each register slot is a field of the context: the general-purpose
//! registers `c->r[n]`, the flags one byte each by name (`if` is `c->if_`),
//! the segment selectors `c->seg[n]`, `c->xmm[n]`, the physical x87
//! registers `c->st[n]` (an 80-bit value in a 16-byte field) and the x87
//! control, status and tag words by name. `lift` keeps no state and does
//! no I/O, so code written at run time lifts through it too.

use relift_guest::{Frontend, Home, IntrinsicSig, LiftFailure, ReturnLink};
use relift_ir::{Block, CryptoOp, FpOp, Reg, RegFile, Width};

pub(crate) fn crypto_call(op: CryptoOp, arg: &str) -> String {
    let f = match op {
        CryptoOp::AesSubBytes => "rl_x86_aes_subbytes",
        CryptoOp::AesInvSubBytes => "rl_x86_aes_invsubbytes",
        CryptoOp::AesMixColumns => "rl_x86_aes_mixcolumns",
        CryptoOp::AesInvMixColumns => "rl_x86_aes_invmixcolumns",
    };
    format!("{f}({arg})")
}

use crate::lift::{
    CPUID, EIP, LOAD_IF, LOAD_SEG, PORT_IN, PORT_OUT, RDMSR, RDTSC, STORE_IF, STR, STRV, SYS,
    WRMSR, lift_bytes, lift_bytes_sys, order,
};
use crate::regs;

/// The intrinsics the lifted blocks call.
const INTRINSICS: &[IntrinsicSig] = &[
    IntrinsicSig {
        name: EIP,
        args: 1,
        result: false,
    },
    IntrinsicSig {
        name: LOAD_SEG,
        args: 2,
        result: true,
    },
    IntrinsicSig {
        name: CPUID,
        args: 3,
        result: true,
    },
    IntrinsicSig {
        name: RDTSC,
        args: 0,
        result: true,
    },
    IntrinsicSig {
        name: STR,
        args: 6,
        result: true,
    },
    IntrinsicSig {
        name: STRV,
        args: 6,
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
];

/// The intrinsics the system set adds.
const SYS_INTRINSICS: &[IntrinsicSig] = &[
    IntrinsicSig {
        name: PORT_IN,
        args: 2,
        result: true,
    },
    IntrinsicSig {
        name: PORT_OUT,
        args: 3,
        result: false,
    },
    IntrinsicSig {
        name: RDMSR,
        args: 1,
        result: true,
    },
    IntrinsicSig {
        name: WRMSR,
        args: 2,
        result: false,
    },
    IntrinsicSig {
        name: SYS,
        args: 3,
        result: true,
    },
];

/// The IA-32 frontend.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct X86 {
    ordered: bool,
}

/// The IA-32 frontend with plain memory accesses, for x86 hosts.
pub const X86: X86 = X86 { ordered: false };

impl X86 {
    /// The frontend of CPL 0 code on the system profile's CPU (a Pentium
    /// III): the system templates, whose privileged instructions call the
    /// guest layer through `x86.port_in`, `x86.port_out`, `x86.rdmsr`,
    /// `x86.wrmsr` and `x86.sys`, and no SSE2 or later.
    pub fn system() -> X86Sys {
        X86Sys { ordered: false }
    }

    /// This frontend with x86-TSO ordered memory accesses when `on`, for
    /// weakly ordered hosts (see [`crate::lift::tso`]).
    #[must_use]
    pub const fn ordered(self, on: bool) -> X86 {
        X86 { ordered: on }
    }

    /// Whether memory accesses are x86-TSO ordered.
    #[must_use]
    pub const fn is_ordered(self) -> bool {
        self.ordered
    }
}

/// The IA-32 frontend of CPL 0 code ([`X86::system`]): [`X86`] but for
/// lifting and the system intrinsics.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct X86Sys {
    ordered: bool,
}

impl X86Sys {
    /// This frontend with x86-TSO ordered memory accesses when `on`, for
    /// weakly ordered hosts (see [`crate::lift::tso`]).
    #[must_use]
    pub const fn ordered(self, on: bool) -> X86Sys {
        X86Sys { ordered: on }
    }

    /// Whether memory accesses are x86-TSO ordered.
    #[must_use]
    pub const fn is_ordered(self) -> bool {
        self.ordered
    }
}

/// The C of one of the system intrinsics.
fn sys_intrinsic(name: &str, args: &[String]) -> Option<String> {
    Some(match (name, args) {
        (PORT_IN, [p, w]) => format!("rl_x86_port_in(c, (uint32_t)({p}), (unsigned)({w}))"),
        (PORT_OUT, [p, v, w]) => {
            format!("rl_x86_port_out(c, (uint32_t)({p}), (uint32_t)({v}), (unsigned)({w}))")
        }
        (RDMSR, [m]) => format!("rl_x86_rdmsr(c, (uint32_t)({m}))"),
        (WRMSR, [m, v]) => format!("rl_x86_wrmsr(c, (uint32_t)({m}), (uint64_t)({v}))"),
        (SYS, [op, a, x]) => {
            format!("rl_x86_sys(c, mem, (unsigned)({op}), (uint64_t)({a}), (uint64_t)({x}))")
        }
        _ => return None,
    })
}

impl Frontend for X86Sys {
    fn granule(&self) -> u64 {
        X86.granule()
    }

    fn regs(&self) -> RegFile {
        X86.regs()
    }

    fn stack_pointer(&self) -> Option<Reg> {
        X86.stack_pointer()
    }

    fn pad_resume(&self) -> Option<&'static str> {
        X86.pad_resume()
    }

    fn preserved(&self) -> Vec<Reg> {
        X86.preserved()
    }

    fn return_on_stack(&self) -> bool {
        X86.return_on_stack()
    }

    fn bookkeeping(&self) -> Vec<Reg> {
        X86.bookkeeping()
    }

    fn lift(&self, bytes: &[u8], pc: u64) -> Result<Block, LiftFailure> {
        lift_bytes_sys(bytes, pc as u32)
            .map(|l| order(l.block, self.ordered))
            .map_err(|e| LiftFailure {
                insn: insn_word(bytes),
                message: e.to_string(),
            })
    }

    fn abi_headers(&self) -> &'static [&'static str] {
        X86.abi_headers()
    }

    fn home(&self, reg: Reg) -> Home {
        X86.home(reg)
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        sys_intrinsic(name, args).or_else(|| X86.intrinsic(name, args))
    }

    fn crypto(&self, op: CryptoOp, arg: &str) -> Option<String> {
        X86.crypto(op, arg)
    }

    fn intrinsic_list(&self) -> &'static [IntrinsicSig] {
        static ALL: std::sync::OnceLock<Vec<IntrinsicSig>> = std::sync::OnceLock::new();
        ALL.get_or_init(|| {
            let mut v = X86.intrinsic_list().to_vec();
            v.extend_from_slice(SYS_INTRINSICS);
            v
        })
    }

    fn unreachable_trap(&self, code: u32) -> bool {
        X86.unreachable_trap(code)
    }

    fn trap(&self, code: u32) -> String {
        X86.trap(code)
    }

    fn undefined(&self, pc: u64, insn: u64) -> String {
        X86.undefined(pc, insn)
    }

    fn monitor(&self) -> &'static str {
        X86.monitor()
    }

    fn preempt_resume_fn(&self) -> &'static str {
        X86.preempt_resume_fn()
    }

    fn preempt_clock(&self) -> Option<&'static str> {
        X86.preempt_clock()
    }

    fn return_link(&self) -> Option<ReturnLink> {
        X86.return_link()
    }

    fn fp(
        &self,
        op: FpOp,
        from: Width,
        to: Width,
        args: &[String],
        reg: &dyn Fn(Reg) -> String,
    ) -> Option<String> {
        X86.fp(op, from, to, args, reg)
    }

    fn fp_state(&self) -> Vec<Reg> {
        X86.fp_state()
    }

    fn guard_state(&self, code: u32) -> Option<Reg> {
        X86.guard_state(code)
    }

    fn guard_slow(&self, code: u32, pc: u64, insn: u64) -> Option<String> {
        X86.guard_slow(code, pc, insn)
    }
}

/// The instruction bytes at the start of `bytes`, first byte in the top
/// byte, for reports.
fn insn_word(bytes: &[u8]) -> u64 {
    let mut w = [0u8; 8];
    let n = bytes.len().min(8);
    w[..n].copy_from_slice(&bytes[..n]);
    u64::from_be_bytes(w)
}

impl Frontend for X86 {
    fn granule(&self) -> u64 {
        1
    }

    fn regs(&self) -> RegFile {
        regs::regs()
    }

    fn stack_pointer(&self) -> Option<Reg> {
        Some(regs::ESP)
    }

    fn pad_resume(&self) -> Option<&'static str> {
        Some("rl_x86_pad_resume")
    }

    fn preserved(&self) -> Vec<Reg> {
        vec![regs::EBX, regs::ESP, regs::EBP, regs::ESI, regs::EDI]
    }

    fn return_on_stack(&self) -> bool {
        true
    }

    fn bookkeeping(&self) -> Vec<Reg> {
        vec![regs::FIP, regs::FOP, regs::FDP]
    }

    fn lift(&self, bytes: &[u8], pc: u64) -> Result<Block, LiftFailure> {
        lift_bytes(bytes, pc as u32)
            .map(|l| order(l.block, self.ordered))
            .map_err(|e| LiftFailure {
                insn: insn_word(bytes),
                message: e.to_string(),
            })
    }

    fn abi_headers(&self) -> &'static [&'static str] {
        &["relift/x86/abi.h"]
    }

    fn home(&self, reg: Reg) -> Home {
        let i = reg.0;
        let base = |r: Reg| i - r.0;
        Home::Field(match reg {
            r if r.0 < regs::CF.0 => format!("c->r[{i}]"),
            r if (regs::ES.0..regs::FS_BASE.0).contains(&r.0) => {
                format!("c->seg[{}]", base(regs::ES))
            }
            r if (regs::XMM0.0..regs::MXCSR.0).contains(&r.0) => {
                format!("c->xmm[{}]", base(regs::XMM0))
            }
            r if (regs::ST0.0..regs::FCW.0).contains(&r.0) => {
                format!("c->st[{}]", base(regs::ST0))
            }
            r if (regs::YMMH0.0..regs::YMMH0.0 + 8).contains(&r.0) => {
                format!("c->ymmh[{}]", base(regs::YMMH0))
            }
            regs::IF => "c->if_".into(),
            _ => format!("c->{}", regs::DECLS[reg.index()].name),
        })
    }

    fn crypto(&self, op: CryptoOp, arg: &str) -> Option<String> {
        Some(crypto_call(op, arg))
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        Some(match (name, args) {
            (EIP, [v]) => format!("rl_x86_eip(c, (uint32_t)({v}))"),
            (LOAD_SEG, [s, v]) => format!("rl_x86_load_seg(c, (unsigned)({s}), (uint16_t)({v}))"),
            (CPUID, [leaf, sub, reg]) => {
                format!(
                    "rl_x86_cpuid((uint32_t)({leaf}), (uint32_t)({sub}), (unsigned)({reg}), {}u, {}u)",
                    crate::features::edx(),
                    crate::features::ecx()
                )
            }
            (RDTSC, []) => "rl_x86_rdtsc()".to_string(),
            (STR, [spec, esi, edi, ecx, eax, df]) => {
                format!(
                    "rl_x86_str(mem, (uint32_t)({spec}), (uint32_t)({esi}), (uint32_t)({edi}), (uint32_t)({ecx}), (uint32_t)({eax}), (uint32_t)({df}))"
                )
            }
            (STRV, [spec, esi, edi, n, eax, df]) => {
                format!(
                    "rl_x86_strv(mem, (uint32_t)({spec}), (uint32_t)({esi}), (uint32_t)({edi}), (uint32_t)({n}), (uint32_t)({eax}), (uint32_t)({df}))"
                )
            }
            (n, a) if crate::lift::fp::by_name(n).is_some_and(|f| f.args + 1 == a.len()) => {
                let a: Vec<String> = a.iter().map(|x| format!("(rl_u128)({x})")).collect();
                format!("rl_x86_{}({})", &n[4..], a.join(", "))
            }
            (LOAD_IF, [g, a, n]) => {
                format!("rl_x86_load_if(mem, (unsigned)({g}), (uint32_t)({a}), (unsigned)({n}))")
            }
            (STORE_IF, [g, a, v, n]) => format!(
                "rl_x86_store_if(mem, (unsigned)({g}), (uint32_t)({a}), (rl_u128)({v}), (unsigned)({n}))"
            ),
            _ => return None,
        })
    }

    fn intrinsic_list(&self) -> &'static [IntrinsicSig] {
        static ALL: std::sync::OnceLock<Vec<IntrinsicSig>> = std::sync::OnceLock::new();
        ALL.get_or_init(|| crate::with_fp(INTRINSICS))
    }

    fn unreachable_trap(&self, code: u32) -> bool {
        // int3 (#BP, a software interrupt 3 with the address after it) and
        // ud2 (#UD, fault vector 6)
        code == relift_cpu_x86_rt::lift::INT_BASE + 3
            || code == relift_cpu_x86_rt::lift::FAULT_BASE + 6
    }

    fn trap(&self, code: u32) -> String {
        format!("rl_x86_trap(c, mem, {code:#x}u)")
    }

    fn undefined(&self, pc: u64, insn: u64) -> String {
        format!("rl_undefined(c, mem, UINT64_C({pc:#x}), UINT64_C({insn:#x}))")
    }

    fn monitor(&self) -> &'static str {
        "NULL"
    }

    fn preempt_resume_fn(&self) -> &'static str {
        "rl_x86_preempt_resume"
    }

    fn preempt_clock(&self) -> Option<&'static str> {
        Some("c->time")
    }

    fn return_link(&self) -> Option<ReturnLink> {
        Some(ReturnLink {
            elsewhere: "rl_x86_ret_elsewhere",
            host_deep: Some("rl_x86_host_deep(c)"),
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

    fn guard_slow(&self, code: u32, pc: u64, _insn: u64) -> Option<String> {
        Some(format!(
            "rl_x86_guard_trap(c, mem, {code:#x}u, UINT64_C({pc:#x}))"
        ))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::lift::{FAULT_BASE, TRAP_INT80, TRAP_SYSENTER};
    use relift_ir::{Flow, Next};

    #[test]
    fn homes_follow_the_context_layout() {
        let f = X86;
        assert_eq!(f.home(regs::EAX), Home::Field("c->r[0]".into()));
        assert_eq!(f.home(regs::EDI), Home::Field("c->r[7]".into()));
        assert_eq!(f.home(regs::CF), Home::Field("c->cf".into()));
        assert_eq!(f.home(regs::IF), Home::Field("c->if_".into()));
        assert_eq!(f.home(regs::seg(5)), Home::Field("c->seg[5]".into()));
        assert_eq!(f.home(regs::GS_BASE), Home::Field("c->gs_base".into()));
        assert_eq!(f.home(regs::xmm(7)), Home::Field("c->xmm[7]".into()));
        assert_eq!(f.home(regs::MXCSR), Home::Field("c->mxcsr".into()));
        assert_eq!(f.home(regs::st(3)), Home::Field("c->st[3]".into()));
        assert_eq!(f.home(regs::ymmh(5)), Home::Field("c->ymmh[5]".into()));
        assert_eq!(f.home(regs::FTW), Home::Field("c->ftw".into()));
        for i in 0..f.regs().len() {
            let Home::Field(h) = f.home(Reg(i as u16)) else {
                panic!("slot {i} has no field");
            };
            assert!(h.starts_with("c->"), "{h}");
        }
    }

    #[test]
    fn system_calls_trap_with_eip_after_the_instruction() {
        let f = X86;
        let b = f.lift(&[0xCD, 0x80], 0x1000).expect("lifts");
        assert_eq!(b.exit.flow, Flow::Trap(TRAP_INT80));
        assert_eq!(b.exit.next, Next::Const(0x1002));
        assert_eq!(b.len, 2);
        let b = f.lift(&[0x0F, 0x34], 0x2000).expect("lifts");
        assert_eq!(b.exit.flow, Flow::Trap(TRAP_SYSENTER));
        assert_eq!(b.exit.next, Next::Const(0x2002));
        assert_eq!(f.trap(TRAP_INT80), "rl_x86_trap(c, mem, 0x280u)");
    }

    #[test]
    fn an_undefined_opcode_traps_at_the_instruction() {
        let b = X86.lift(&[0x0F, 0x0B], 0x3000).expect("lifts");
        assert_eq!(b.exit.flow, Flow::Trap(FAULT_BASE + 6));
        assert_eq!(b.exit.next, Next::Const(0x3000));
    }

    #[test]
    fn every_intrinsic_has_c_and_a_signature() {
        let f = X86;
        for s in f.intrinsic_list() {
            let args: Vec<String> = (0..s.args).map(|i| format!("a{i}")).collect();
            assert!(f.intrinsic(s.name, &args).is_some(), "{}", s.name);
        }
    }

    #[test]
    fn segment_loads_go_through_the_guest_layer() {
        use relift_ir::interp::{Error, FlatMemory, Intrinsics, State, run};
        struct Gdt;
        impl Intrinsics for Gdt {
            fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, Error> {
                assert_eq!(name, LOAD_SEG);
                Ok(if args == [5, 0x63] { 0x7000 } else { 0 })
            }
        }
        for (code, len) in [(&[0x8E, 0xE8][..], 2), (&[0x0F, 0xA9][..], 2)] {
            let b = X86.lift(code, 0x1000).expect("lifts");
            assert_eq!(b.len, len);
            let mut st = State::new(regs::regs().len());
            st.regs[regs::EAX.index()] = 0x63;
            st.regs[regs::ESP.index()] = 0x100;
            let mut mem = FlatMemory {
                base: 0,
                bytes: vec![0; 0x200],
            };
            mem.bytes[0x100] = 0x63;
            run(&b, &mut st, &mut mem, &mut Gdt).expect("runs");
            assert_eq!(st.regs[regs::seg(5).index()], 0x63);
            assert_eq!(st.regs[regs::GS_BASE.index()], 0x7000);
        }
    }

    #[test]
    fn lift_failures_carry_the_bytes() {
        let e = X86.lift(&[0x66], 0).expect_err("truncated");
        assert_eq!(e.insn, 0x6600_0000_0000_0000);
    }
}
