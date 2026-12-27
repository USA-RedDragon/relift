//! The x86-64 [`Frontend`]: lifting 64-bit mode code through
//! [`crate::lift::lift_bytes64`], and the context layout of
//! `runtime/cpus/x64` (`relift/x64/abi.h`).
//!
//! The slots are those of [`crate::regs64`], each a field of the context as
//! for IA-32 ([`crate::X86`]): the sixteen general-purpose registers
//! `c->r[n]`, the flags one byte each by name (`if` is `c->if_`), the
//! segment selectors `c->seg[n]`, `c->xmm[n]` and the physical x87
//! registers `c->st[n]`. `SYSCALL` traps with
//! [`crate::lift::TRAP_SYSCALL`].

use relift_guest::{Frontend, Home, IntrinsicSig, LiftFailure, ReturnLink};
use relift_ir::{BinOp, Block, Builder, CmpOp, CryptoOp, FpOp, Op, Reg, RegFile, Value, Width};

use crate::lift::{
    CPUID, DESC, EIP, FAULT_BASE, LOAD_IF, LOAD_SEG, RDTSC, STORE_IF, STR, STRV, ZEN2_RCP_F32,
    ZEN2_RSQRT_F32, lift_bytes64, lift_bytes64_jaguar, lift_bytes64_zen2, order,
};
use crate::regs64 as regs;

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
        name: DESC,
        args: 1,
        result: true,
    },
    IntrinsicSig {
        name: STR,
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
    IntrinsicSig {
        name: STRV,
        args: 6,
        result: true,
    },
    IntrinsicSig {
        name: ZEN2_RCP_F32,
        args: 1,
        result: true,
    },
    IntrinsicSig {
        name: ZEN2_RSQRT_F32,
        args: 1,
        result: true,
    },
];

/// The calling convention of an x86-64 guest: which registers a call keeps.
/// Discovery relies on it to carry known values (a table base) over calls;
/// lifted code carries every register, so a callee that breaks the
/// convention runs as it does natively.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Abi {
    /// System V (Linux, macOS): RBX, RSP, RBP and R12-R15 are kept; every
    /// vector register is clobbered.
    #[default]
    SysV,
    /// Windows x64: RBX, RSP, RBP, RSI, RDI, R12-R15 and XMM6-XMM15 (their
    /// low 128 bits) are kept; RAX, RCX, RDX, R8-R11, XMM0-XMM5 and the
    /// upper halves of the YMM registers are clobbered.
    Win64,
}

impl Abi {
    /// The registers a call keeps.
    #[must_use]
    pub fn preserved(self) -> Vec<Reg> {
        let mut r = vec![
            regs::RBX,
            regs::RSP,
            regs::RBP,
            regs::R12,
            regs::R13,
            regs::R14,
            regs::R15,
        ];
        if self == Abi::Win64 {
            r.extend([regs::RSI, regs::RDI]);
            r.extend((6..16).map(|i| Reg(regs::XMM0.0 + i)));
        }
        r
    }
}

/// The console CPU whose missing extensions a frontend refuses.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
enum Cpu {
    /// Every extension a template lifts.
    #[default]
    Any,
    /// The PlayStation 4's AMD Jaguar.
    Jaguar,
    /// The PlayStation 5's AMD Zen 2.
    Zen2,
}

/// The x86-64 frontend, for one calling convention.
#[derive(Clone, Copy, Debug, Default)]
pub struct X64 {
    abi: Abi,
    cpu: Cpu,
    ordered: bool,
    compact_flags: bool,
}

/// The x86-64 frontend for System V guests (Linux).
pub const X64: X64 = X64 {
    abi: Abi::SysV,
    cpu: Cpu::Any,
    ordered: false,
    compact_flags: false,
};

impl X64 {
    /// The x86-64 frontend for Windows guests.
    pub const WIN64: X64 = X64 {
        abi: Abi::Win64,
        cpu: Cpu::Any,
        ordered: false,
        compact_flags: false,
    };

    /// The x86-64 frontend for the PlayStation 4's AMD Jaguar: System V
    /// calls, and instructions of extensions Jaguar does not have (AVX2,
    /// FMA3, BMI2 and later) refused at lift time.
    #[must_use]
    pub const fn jaguar() -> X64 {
        X64 {
            abi: Abi::SysV,
            cpu: Cpu::Jaguar,
            ordered: false,
            compact_flags: false,
        }
    }

    /// The x86-64 frontend for the PlayStation 5's AMD Zen 2: System V
    /// calls, and instructions of extensions Zen 2 does not have (AVX-512,
    /// AVX-VNNI, GFNI, VAES and VPCLMULQDQ on 256 bits, MOVDIRI and later)
    /// refused at lift time.
    #[must_use]
    pub const fn zen2() -> X64 {
        X64 {
            abi: Abi::SysV,
            cpu: Cpu::Zen2,
            ordered: false,
            compact_flags: false,
        }
    }

    /// This frontend with x86-TSO ordered memory accesses when `on`, for
    /// weakly ordered hosts (see [`crate::lift::tso`]).
    #[must_use]
    pub const fn ordered(self, on: bool) -> X64 {
        X64 {
            ordered: on,
            ..self
        }
    }

    /// Use compact exact parity and auxiliary carry expressions for ADD, SUB and CMP.
    #[must_use]
    pub const fn compact_arithmetic_flags(self, on: bool) -> X64 {
        X64 {
            compact_flags: on,
            ..self
        }
    }

    /// Whether memory accesses are x86-TSO ordered.
    #[must_use]
    pub const fn is_ordered(self) -> bool {
        self.ordered
    }

    /// Its calling convention.
    #[must_use]
    pub fn abi(self) -> Abi {
        self.abi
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

impl Frontend for X64 {
    fn granule(&self) -> u64 {
        1
    }

    fn regs(&self) -> RegFile {
        regs::regs()
    }

    fn stack_pointer(&self) -> Option<Reg> {
        Some(regs::RSP)
    }

    fn pad_resume(&self) -> Option<&'static str> {
        Some("rl_x64_pad_resume")
    }

    fn preserved(&self) -> Vec<Reg> {
        self.abi.preserved()
    }

    fn return_on_stack(&self) -> bool {
        true
    }

    fn bookkeeping(&self) -> Vec<Reg> {
        vec![regs::FIP, regs::FOP, regs::FDP]
    }

    fn lift(&self, bytes: &[u8], pc: u64) -> Result<Block, LiftFailure> {
        let lifted = match self.cpu {
            Cpu::Any => lift_bytes64(bytes, pc),
            Cpu::Jaguar => lift_bytes64_jaguar(bytes, pc),
            Cpu::Zen2 => lift_bytes64_zen2(bytes, pc),
        };
        lifted
            .map(|l| {
                let block = if self.compact_flags {
                    crate::arithmetic_flags::compact(l.block, bytes)
                } else {
                    l.block
                };
                order(block, self.ordered)
            })
            .map_err(|e| LiftFailure {
                insn: insn_word(bytes),
                message: e.to_string(),
            })
    }

    fn abi_headers(&self) -> &'static [&'static str] {
        &["relift/x64/abi.h"]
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
            r if (regs::YMMH0.0..regs::YMMH0.0 + 16).contains(&r.0) => {
                format!("c->ymmh[{}]", base(regs::YMMH0))
            }
            regs::IF => "c->if_".into(),
            _ => format!("c->{}", regs::DECLS[reg.index()].name),
        })
    }

    fn crypto(&self, op: CryptoOp, arg: &str) -> Option<String> {
        Some(crate::frontend::crypto_call(op, arg))
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        Some(match (name, args) {
            (EIP, [v]) => format!("rl_x64_eip(c, (uint64_t)({v}))"),
            (LOAD_IF, [g, a, n]) => {
                format!("rl_x64_load_if(mem, (unsigned)({g}), (uint64_t)({a}), (unsigned)({n}))")
            }
            (STORE_IF, [g, a, v, n]) => format!(
                "rl_x64_store_if(mem, (unsigned)({g}), (uint64_t)({a}), (rl_u128)({v}), (unsigned)({n}))"
            ),
            (LOAD_SEG, [s, v]) => format!("rl_x64_load_seg(c, (unsigned)({s}), (uint16_t)({v}))"),
            (CPUID, [leaf, sub, reg]) => {
                format!(
                    "rl_x86_cpuid((uint32_t)({leaf}), (uint32_t)({sub}), (unsigned)({reg}), {}u, {}u)",
                    crate::features::edx(),
                    crate::features::ecx()
                )
            }
            (RDTSC, []) => "rl_x86_rdtsc()".to_string(),
            (DESC, [which]) => format!("rl_x64_desc((unsigned)({which}))"),
            (ZEN2_RCP_F32, [v]) => format!("rl_x86_zen2_rcp_f32((uint32_t)({v}))"),
            (ZEN2_RSQRT_F32, [v]) => format!("rl_x86_zen2_rsqrt_f32((uint32_t)({v}))"),
            (STR, [spec, rsi, rdi, rcx, rax, df]) => format!(
                "rl_x64_str(mem, (uint32_t)({spec}), (uint64_t)({rsi}), (uint64_t)({rdi}), (uint64_t)({rcx}), (uint64_t)({rax}), (uint64_t)({df}))"
            ),
            (STRV, [spec, rsi, rdi, n, rax, df]) => format!(
                "rl_x64_strv(mem, (uint32_t)({spec}), (uint64_t)({rsi}), (uint64_t)({rdi}), (uint64_t)({n}), (uint64_t)({rax}), (uint64_t)({df}))"
            ),
            (n, a) if crate::lift::fp::by_name(n).is_some_and(|f| f.args + 1 == a.len()) => {
                let a: Vec<String> = a.iter().map(|x| format!("(rl_u128)({x})")).collect();
                format!("rl_x86_{}({})", &n[4..], a.join(", "))
            }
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
        format!("rl_x64_trap(c, mem, {code:#x}u)")
    }

    fn undefined(&self, pc: u64, insn: u64) -> String {
        format!("rl_undefined(c, mem, UINT64_C({pc:#x}), UINT64_C({insn:#x}))")
    }

    fn monitor(&self) -> &'static str {
        "NULL"
    }

    fn preempt_resume_fn(&self) -> &'static str {
        "rl_x64_preempt_resume"
    }

    fn preempt_clock(&self) -> Option<&'static str> {
        Some("c->time")
    }

    fn return_link(&self) -> Option<ReturnLink> {
        Some(ReturnLink {
            elsewhere: "rl_x64_ret_elsewhere",
            host_deep: Some("rl_x64_host_deep(c)"),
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
            "rl_x64_guard_trap(c, mem, {code:#x}u, UINT64_C({pc:#x}))"
        ))
    }

    fn indexed_guard_handler(&self) -> Option<&'static str> {
        Some("rl_x64_guard_trap")
    }

    fn guard_ends(&self, code: u32) -> bool {
        (FAULT_BASE..FAULT_BASE + 32).contains(&code)
    }

    fn guard_addr(&self, b: &Block, at: usize) -> Option<Value> {
        let Op::Guard(cond, code) = b.insts.get(at)?.op else {
            return None;
        };
        if !canonical_code(code) {
            return None;
        }
        let top = |v: Value, ones: u128| -> Option<Value> {
            let Op::Cmp(CmpOp::Ne, x, k) = b.insts.get(v.index())?.op else {
                return None;
            };
            let Op::Const(c) = b.insts.get(k.index())?.op else {
                return None;
            };
            let e = b.insts.get(x.index())?;
            match e.op {
                Op::Extract(a, 47) if c.get() == ones && e.width == Some(Width::new(17)) => Some(a),
                _ => None,
            }
        };
        let Op::Bin(BinOp::And, l, r) = b.insts.get(cond.index())?.op else {
            return None;
        };
        let (a, z) = match (top(l, 0), top(r, 0x1_FFFF), top(l, 0x1_FFFF), top(r, 0)) {
            (Some(a), Some(z), _, _) | (_, _, Some(a), Some(z)) => (a, z),
            _ => return None,
        };
        (a == z).then_some(a)
    }

    fn range_guard(&self, code: u32, b: &mut Builder, lo: Value, hi: Value) -> Option<Value> {
        if !canonical_code(code) {
            return None;
        }
        let bad = |b: &mut Builder, a: Value| {
            let w = Width::new(17);
            let top = b.extract(a, 47, w);
            let zero = b.konst(w, 0);
            let ones = b.konst(w, 0x1_FFFF);
            let nz = b.cmp(CmpOp::Ne, top, zero);
            let no = b.cmp(CmpOp::Ne, top, ones);
            b.and(nz, no)
        };
        let l = bad(b, lo);
        let h = bad(b, hi);
        Some(b.or(l, h))
    }
}

/// Whether guards with `code` are the #SS(0) or #GP(0) of a non-canonical
/// linear address: one address is canonical when bits 63:47 are all equal,
/// and every address between two canonical ones less than 2^47 apart (going
/// up, wrapping) is canonical too.
fn canonical_code(code: u32) -> bool {
    code == FAULT_BASE + 12 || code == FAULT_BASE + 13
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::lift::{FAULT_BASE, TRAP_SYSCALL};
    use relift_ir::interp::{Error, FlatMemory, Intrinsics, State, run};
    use relift_ir::{Flow, Next};

    struct NoIntrinsics;

    impl Intrinsics for NoIntrinsics {
        fn call(&mut self, name: &'static str, _args: &[u128]) -> Result<u128, Error> {
            assert_eq!(name, EIP);
            Ok(0)
        }
    }

    #[test]
    fn homes_follow_the_context_layout() {
        let f = X64;
        assert_eq!(f.home(regs::RAX), Home::Field("c->r[0]".into()));
        assert_eq!(f.home(regs::R15), Home::Field("c->r[15]".into()));
        assert_eq!(f.home(regs::CF), Home::Field("c->cf".into()));
        assert_eq!(f.home(regs::IF), Home::Field("c->if_".into()));
        assert_eq!(f.home(regs::seg(5)), Home::Field("c->seg[5]".into()));
        assert_eq!(f.home(regs::FS_BASE), Home::Field("c->fs_base".into()));
        assert_eq!(f.home(regs::xmm(15)), Home::Field("c->xmm[15]".into()));
        assert_eq!(f.home(regs::st(3)), Home::Field("c->st[3]".into()));
        assert_eq!(f.home(regs::FDP), Home::Field("c->fdp".into()));
        for i in 0..f.regs().len() {
            let Home::Field(h) = f.home(Reg(i as u16)) else {
                panic!("slot {i} has no field");
            };
            assert!(h.starts_with("c->"), "{h}");
        }
    }

    #[test]
    fn syscall_traps_with_rip_after_it() {
        let b = X64.lift(&[0x0F, 0x05], 0x7FFF_0000_1000).expect("lifts");
        assert_eq!(b.exit.flow, Flow::Trap(TRAP_SYSCALL));
        assert_eq!(b.exit.next, Next::Const(0x7FFF_0000_1002));
        assert_eq!(b.len, 2);
        assert_eq!(X64.trap(TRAP_SYSCALL), "rl_x64_trap(c, mem, 0x301u)");
    }

    #[test]
    fn i386_only_opcodes_raise_ud() {
        for code in [&[0x06][..], &[0x27], &[0x60], &[0xCE], &[0xD4, 0x0A]] {
            let b = X64.lift(code, 0x3000).expect("lifts");
            assert_eq!(b.exit.flow, Flow::Trap(FAULT_BASE + 6), "{code:02x?}");
            assert_eq!(b.exit.next, Next::Const(0x3000));
        }
    }

    #[test]
    fn rip_relative_operands_count_from_the_next_instruction() {
        let pc = 0x5555_0000_0000u64;
        // mov rax, [rip + 0x10]; mov dword [rip + 0x20], 0x11223344
        let b = X64
            .lift(&[0x48, 0x8B, 0x05, 0x10, 0, 0, 0], pc)
            .expect("lifts");
        assert_eq!(b.len, 7);
        let mut st = State::new(regs::regs().len());
        let mut mem = FlatMemory {
            base: pc,
            bytes: vec![0; 0x100],
        };
        mem.bytes[0x17..0x1F].copy_from_slice(&0x0102_0304_0506_0708u64.to_le_bytes());
        run(&b, &mut st, &mut mem, &mut NoIntrinsics).expect("runs");
        assert_eq!(st.regs[regs::RAX.index()], 0x0102_0304_0506_0708);
        let b = X64
            .lift(&[0xC7, 0x05, 0x20, 0, 0, 0, 0x44, 0x33, 0x22, 0x11], pc)
            .expect("lifts");
        assert_eq!(b.len, 10);
        run(&b, &mut st, &mut mem, &mut NoIntrinsics).expect("runs");
        assert_eq!(mem.bytes[0x2A..0x2E], [0x44, 0x33, 0x22, 0x11]);
    }

    #[test]
    fn every_intrinsic_has_c_and_a_signature() {
        let f = X64;
        for s in f.intrinsic_list() {
            let args: Vec<String> = (0..s.args).map(|i| format!("a{i}")).collect();
            assert!(f.intrinsic(s.name, &args).is_some(), "{}", s.name);
        }
    }
}
