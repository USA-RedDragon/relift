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
use relift_ir::{Block, FpOp, Reg, RegFile, Width};

use crate::lift::{CPUID, EIP, LOAD_IF, LOAD_SEG, RDTSC, STORE_IF, STR, STRV, lift_bytes64};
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
];

/// The x86-64 frontend.
#[derive(Clone, Copy, Debug, Default)]
pub struct X64;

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

    fn preserved(&self) -> Vec<Reg> {
        vec![
            regs::RBX,
            regs::RSP,
            regs::RBP,
            regs::R12,
            regs::R13,
            regs::R14,
            regs::R15,
        ]
    }

    fn return_on_stack(&self) -> bool {
        true
    }

    fn bookkeeping(&self) -> Vec<Reg> {
        vec![regs::FIP, regs::FOP, regs::FDP]
    }

    fn lift(&self, bytes: &[u8], pc: u64) -> Result<Block, LiftFailure> {
        lift_bytes64(bytes, pc)
            .map(|l| l.block)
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
        INTRINSICS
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
