//! Linux MIPS o32, n32 and n64 frontend over the Sail-derived integer profiles.

use relift_cpu_mips::mips32r2::{lift, regs};
use relift_cpu_mips::{mips64r2, user_fp};
use relift_guest::{Frontend, Home, IntrinsicSig, LiftFailure, Module, ReturnLink};
use relift_ir::{Block, Endian, Flow, FpOp, Inst, Konst, Next, Op, Reg, RegFile, Value, Width};
use relift_objfile::{Kind, Machine, Object};

const EF_MIPS32R2_O32: u32 = 0x7000_1000;
const EF_MIPS64R2_N32: u32 = 0x8000_0020;
const EF_MIPS64R2_N64: u32 = 0x8000_0000;
const EF_MIPS_LINK_FLAGS: u32 = 7;
const MIPS_ABI_FP_DOUBLE: u8 = 1;
const MIPS_ABI_FP_SOFT: u8 = 3;
const MIPS_ABI_FP_XX: u8 = 5;
const TRAP_PC: &str = "mips.linux.trap_pc";
const WIDE_INTRINSICS: &[IntrinsicSig] = &with_fp::<46>(&wide_intrinsics());
const INTRINSICS: &[IntrinsicSig] = &with_fp::<39>(BASE);

const fn with_fp<const N: usize>(base: &[IntrinsicSig]) -> [IntrinsicSig; N] {
    let mut items = [const { intrinsic(user_fp::COMPARE, 5, true) }; N];
    let mut i = 0;
    while i < base.len() {
        items[i] = base[i];
        i += 1;
    }
    let mut j = 0;
    while j < user_fp::CALLS.len() {
        items[i] = intrinsic(user_fp::CALLS[j][0], 4, true);
        items[i + 1] = intrinsic(user_fp::CALLS[j][1], 4, true);
        i += 2;
        j += 1;
    }
    assert!(i + 1 == N);
    items
}
const fn intrinsic(name: &'static str, args: usize, result: bool) -> IntrinsicSig {
    IntrinsicSig { name, args, result }
}

const fn wide_intrinsics() -> [IntrinsicSig; 17] {
    let mut items = [const { intrinsic(TRAP_PC, 1, false) }; 17];
    let mut i = 0;
    while i < 8 {
        items[1 + i] = intrinsic(mips64r2::lift::LOAD_PART[i], 2, true);
        items[9 + i] = intrinsic(mips64r2::lift::STORE_PART[i], 3, false);
        i += 1;
    }
    items
}

const BASE: &[IntrinsicSig] = &[
    intrinsic(TRAP_PC, 1, false),
    intrinsic(lift::SYNC_IF, 1, false),
    intrinsic(lift::LOAD_PART[0], 2, true),
    intrinsic(lift::LOAD_PART[1], 2, true),
    intrinsic(lift::LOAD_PART[2], 2, true),
    intrinsic(lift::LOAD_PART[3], 2, true),
    intrinsic(lift::STORE_PART[0], 3, false),
    intrinsic(lift::STORE_PART[1], 3, false),
    intrinsic(lift::STORE_PART[2], 3, false),
    intrinsic(lift::STORE_PART[3], 3, false),
];

pub(crate) fn validate_executable(object: &Object) -> Result<(), &'static str> {
    let expected = match object.machine {
        Machine::Mips32 | Machine::Mips32El => EF_MIPS32R2_O32,
        Machine::MipsN32 | Machine::MipsN32El => EF_MIPS64R2_N32,
        Machine::Mips64 | Machine::Mips64El => EF_MIPS64R2_N64,
        _ => return Err("not a supported MIPS ELF machine"),
    };
    if object.flags & !EF_MIPS_LINK_FLAGS != expected
        || !matches!(
            object.mips_fp_abi,
            Some(MIPS_ABI_FP_SOFT | MIPS_ABI_FP_DOUBLE | MIPS_ABI_FP_XX)
        )
        || object.kind != Kind::Fixed
        || object.interpreter.is_some()
        || object.dynamic.is_some()
        || object.tls.is_some()
    {
        return Err(
            "MIPS currently requires a fixed-address MIPS32r2 o32 or MIPS64r2 n32/n64 executable with supported FP ABI and without TLS",
        );
    }
    Ok(())
}

/// A Linux MIPS profile selected by the ELF machine and byte order.
pub struct Mips {
    endian: Endian,
    machine: Machine,
}

impl Mips {
    /// Select instruction and data byte order from a validated MIPS ELF image.
    #[must_use]
    pub fn for_object(object: &Object) -> Self {
        Self {
            endian: if object.big_endian {
                Endian::Big
            } else {
                Endian::Little
            },
            machine: object.machine,
        }
    }

    fn o32(&self) -> bool {
        matches!(self.machine, Machine::Mips32 | Machine::Mips32El)
    }

    fn address_width(&self) -> Width {
        if matches!(self.machine, Machine::Mips64 | Machine::Mips64El) {
            Width::W64
        } else {
            Width::W32
        }
    }

    fn word(&self, bytes: &[u8]) -> u64 {
        bytes.first_chunk::<4>().copied().map_or(0, |word| {
            u64::from(match self.endian {
                Endian::Big => u32::from_be_bytes(word),
                Endian::Little => u32::from_le_bytes(word),
            })
        })
    }

    fn memory_order(&self, bits: usize, value: &str) -> String {
        if self.endian == Endian::Big && bits > 8 {
            format!("__builtin_bswap{bits}((uint{bits}_t)({value}))")
        } else {
            format!("(uint{bits}_t)({value})")
        }
    }

    fn partial_shift(&self, n: usize, i: usize) -> usize {
        8 * if self.endian == Endian::Big {
            n - 1 - i
        } else {
            i
        }
    }

    fn load_part(&self, n: usize, cond: &str, addr: &str) -> String {
        let load = if n == 3 {
            let half = self.memory_order(16, &format!("rl_ld16(mem, {addr})"));
            let byte = format!("(uint32_t)rl_ld8(mem, ({addr}) + 2u)");
            if self.endian == Endian::Big {
                format!("((uint32_t)({half}) << 8) | ({byte})")
            } else {
                format!("({half}) | (({byte}) << 16)")
            }
        } else if matches!(n, 5..=7) {
            (0..n)
                .map(|i| {
                    let shift = self.partial_shift(n, i);
                    format!("((uint64_t)rl_ld8(mem, ({addr}) + {i}u) << {shift}u)")
                })
                .collect::<Vec<_>>()
                .join(" | ")
        } else {
            let bits = n * 8;
            self.memory_order(bits, &format!("rl_ld{bits}(mem, {addr})"))
        };
        format!("(({cond}) ? ({load}) : 0u)")
    }

    fn store_part(&self, n: usize, cond: &str, addr: &str, value: &str) -> String {
        let store = if n == 3 {
            let (half, byte) = if self.endian == Endian::Big {
                (format!("({value}) >> 8"), format!("({value})"))
            } else {
                (format!("({value})"), format!("({value}) >> 16"))
            };
            let half = self.memory_order(16, &half);
            format!("rl_st16(mem, {addr}, {half}); rl_st8(mem, ({addr}) + 2u, (uint8_t)({byte}))")
        } else if matches!(n, 5..=7) {
            (0..n)
                .map(|i| {
                    let shift = self.partial_shift(n, i);
                    format!(
                        "rl_st8(mem, ({addr}) + {i}u, (uint8_t)((uint64_t)({value}) >> {shift}u))"
                    )
                })
                .collect::<Vec<_>>()
                .join("; ")
        } else {
            let bits = n * 8;
            let value = self.memory_order(bits, value);
            format!("rl_st{bits}(mem, {addr}, {value})")
        };
        format!("if ({cond}) {{ {store}; }}")
    }
}

impl Frontend for Mips {
    fn address_bits(&self) -> u32 {
        self.address_width().bits()
    }

    fn granule(&self) -> u64 {
        4
    }

    fn regs(&self) -> RegFile {
        if self.o32() {
            *regs::file()
        } else {
            *mips64r2::regs::file()
        }
    }

    fn stack_pointer(&self) -> Option<Reg> {
        Some(regs::gpr(29))
    }

    fn link_register(&self) -> Option<Reg> {
        Some(regs::gpr(31))
    }

    fn preserved(&self) -> Vec<Reg> {
        (16..=23).chain([29, 30]).map(regs::gpr).collect()
    }

    fn lift(&self, bytes: &[u8], pc: u64) -> Result<Block, LiftFailure> {
        let fail = |message| LiftFailure {
            insn: self.word(bytes),
            message,
        };
        let slot = bytes.get(4..8);
        let mut block = if self.o32() {
            let addr =
                u32::try_from(pc).map_err(|_| fail(format!("MIPS32 PC out of range: {pc:#x}")))?;
            lift::lift(addr, bytes, slot, self.endian)
                .map_err(|err| fail(err.to_string()))?
                .block
        } else {
            mips64r2::lift::lift(pc, bytes, slot, self.endian, self.address_width())
                .map_err(|err| fail(err.to_string()))?
                .block
        };
        if let (Flow::Trap(lift::SYSCALL), Next::Const(resume)) = (block.exit.flow, block.exit.next)
        {
            let at = Value(u32::try_from(block.insts.len()).expect("MIPS instruction IR fits u32"));
            block.insts.extend([
                Inst {
                    op: Op::Const(Konst::new(u128::from(resume))),
                    width: Some(Width::W64),
                },
                Inst {
                    op: Op::intrinsic(TRAP_PC, vec![at]),
                    width: None,
                },
            ]);
        }
        Ok(block)
    }

    fn abi_headers(&self) -> &'static [&'static str] {
        if self.o32() {
            &["abi_mips.h"]
        } else {
            &["abi_mips64.h"]
        }
    }

    fn home(&self, reg: Reg) -> Home {
        Home::Field(match reg {
            regs::FCR31 if self.o32() => "c->fcr31".into(),
            mips64r2::regs::FCR31 if !self.o32() => "c->fcr31".into(),
            regs::HI if self.o32() => "c->hi".into(),
            regs::LO if self.o32() => "c->lo".into(),
            regs::USER_LOCAL if self.o32() => "c->userlocal".into(),
            mips64r2::regs::USER_LOCAL if !self.o32() => "c->userlocal".into(),
            _ if self.o32() && reg.index() >= regs::FPR_BASE => {
                format!("c->f[{}]", reg.index() - regs::FPR_BASE)
            }
            _ if !self.o32() && reg.index() >= mips64r2::regs::FPR_BASE => {
                format!("c->f[{}]", reg.index() - mips64r2::regs::FPR_BASE)
            }
            _ => format!("c->r[{}]", reg.index()),
        })
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        let (loads, stores): (&[&str], &[&str]) = if self.o32() {
            (&lift::LOAD_PART, &lift::STORE_PART)
        } else {
            (&mips64r2::lift::LOAD_PART, &mips64r2::lift::STORE_PART)
        };
        match (name, args) {
            (user_fp::COMPARE, [d, s, x, y, cond]) => {
                Some(format!("lx_fp_compare({d}, {s}, {x}, {y}, {cond})"))
            }
            (name, [d, s, x, y]) if user_fp::CALLS.iter().flatten().any(|&n| n == name) => {
                let (op, field) = name.split_once(".pure_")?;
                Some(format!("{op}({d}, {s}, {x}, {y}).{field}"))
            }
            (TRAP_PC, [pc]) => Some(format!("c->pc = {pc}")),
            (lift::SYNC_IF, [cond]) => Some(format!("if ({cond}) rl_dmb_full()")),
            (name, [cond, addr]) => loads
                .iter()
                .position(|&intrinsic| intrinsic == name)
                .map(|i| self.load_part(i + 1, cond, addr)),
            (name, [cond, addr, value]) => stores
                .iter()
                .position(|&intrinsic| intrinsic == name)
                .map(|i| self.store_part(i + 1, cond, addr, value)),
            _ => None,
        }
    }

    fn intrinsic_list(&self) -> &'static [IntrinsicSig] {
        if self.o32() {
            INTRINSICS
        } else {
            WIDE_INTRINSICS
        }
    }

    fn trap(&self, code: u32) -> String {
        format!("rl_mips_trap(c, mem, {code}u)")
    }

    fn undefined(&self, pc: u64, insn: u64) -> String {
        format!("rl_mips_undefined(c, mem, UINT64_C({pc:#x}), UINT64_C({insn:#x}))")
    }

    fn monitor(&self) -> &'static str {
        "&c->excl"
    }

    fn fp(
        &self,
        _: FpOp,
        _: Width,
        _: Width,
        _: &[String],
        _: &dyn Fn(Reg) -> String,
    ) -> Option<String> {
        None
    }

    fn fp_state(&self) -> Vec<Reg> {
        Vec::new()
    }

    fn guard_state(&self, _: u32) -> Option<Reg> {
        None
    }

    fn guard_slow(&self, code: u32, pc: u64, insn: u64) -> Option<String> {
        if self.o32() && code & !lift::IN_DELAY == lift::DIVISION_BY_ZERO {
            return Some(format!("rl_mips_division_by_zero(c, UINT64_C({pc:#x}))"));
        }
        Some(format!(
            "rl_mips_fault(c, mem, {code}u, UINT64_C({pc:#x}), UINT64_C({insn:#x}))"
        ))
    }

    fn return_link(&self) -> Option<ReturnLink> {
        Some(ReturnLink {
            elsewhere: "rl_mips_ret_elsewhere",
            host_deep: None,
        })
    }
}

impl crate::lift::Target for Mips {
    fn clone_continuations_in(&self, f: &relift_analyze::Function) -> Vec<u64> {
        let mut out = Vec::new();
        for (&pc, insn) in &f.insts {
            let relift_analyze::Insn::Lifted(b) = insn else {
                continue;
            };
            if b.insts.iter().any(|i| {
                matches!(
                    i.op,
                    Op::Guard(_, user_fp::FAULT..=user_fp::LAST_FAULT | 0x100d)
                )
            }) {
                out.push(pc);
                out.push(pc + 4);
            }
        }
        out
    }

    fn maps_executable_in(&self, _: &relift_analyze::Function) -> Option<u64> {
        None
    }

    fn raw(&self, module: &Module, pc: u64) -> u64 {
        self.word(module.bytes_at(pc).unwrap_or(&[]))
    }
}
