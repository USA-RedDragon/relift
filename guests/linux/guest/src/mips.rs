//! Linux MIPS32r2 o32 frontend over the Sail-derived integer profile.

use relift_cpu_mips::mips32r2::{lift, regs};
use relift_guest::{Frontend, Home, IntrinsicSig, LiftFailure, Module, ReturnLink};
use relift_ir::{Block, Endian, Flow, FpOp, Inst, Konst, Next, Op, Reg, RegFile, Value, Width};
use relift_objfile::{Kind, Object};

const EF_MIPS32R2_O32: u32 = 0x7000_1000;
const EF_MIPS_LINK_FLAGS: u32 = 7;
const MIPS_ABI_FP_SOFT: u8 = 3;
const TRAP_PC: &str = "mips.linux.trap_pc";
const INTRINSICS: &[IntrinsicSig] = &[IntrinsicSig {
    name: TRAP_PC,
    args: 1,
    result: false,
}];

pub(crate) fn validate_executable(object: &Object) -> Result<(), &'static str> {
    if object.flags & !EF_MIPS_LINK_FLAGS != EF_MIPS32R2_O32
        || object.mips_fp_abi != Some(MIPS_ABI_FP_SOFT)
        || object.kind != Kind::Fixed
        || object.interpreter.is_some()
        || object.dynamic.is_some()
        || object.tls.is_some()
    {
        return Err(
            "MIPS currently requires a fixed-address MIPS32r2 o32 soft-float executable without TLS",
        );
    }
    Ok(())
}

/// The same Linux MIPS32r2 profile for either ELF byte order.
pub struct Mips(Endian);

impl Mips {
    /// Select instruction and data byte order from a validated MIPS ELF image.
    #[must_use]
    pub fn for_object(object: &Object) -> Self {
        Self(if object.big_endian {
            Endian::Big
        } else {
            Endian::Little
        })
    }

    fn word(&self, bytes: &[u8]) -> u64 {
        bytes.first_chunk::<4>().copied().map_or(0, |word| {
            u64::from(match self.0 {
                Endian::Big => u32::from_be_bytes(word),
                Endian::Little => u32::from_le_bytes(word),
            })
        })
    }
}

impl Frontend for Mips {
    fn address_bits(&self) -> u32 {
        32
    }

    fn granule(&self) -> u64 {
        4
    }

    fn regs(&self) -> RegFile {
        *regs::file()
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
        let addr =
            u32::try_from(pc).map_err(|_| fail(format!("MIPS32 PC out of range: {pc:#x}")))?;
        let mut block = lift::lift(addr, bytes, bytes.get(4..8), self.0)
            .map_err(|err| fail(err.to_string()))?
            .block;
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
        &["abi_mips.h"]
    }

    fn home(&self, reg: Reg) -> Home {
        Home::Field(format!("c->r[{}]", reg.index()))
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        match (name, args) {
            (TRAP_PC, [pc]) => Some(format!("c->pc = {pc}")),
            _ => None,
        }
    }

    fn intrinsic_list(&self) -> &'static [IntrinsicSig] {
        INTRINSICS
    }

    fn trap(&self, code: u32) -> String {
        format!("rl_mips_trap(c, mem, {code}u)")
    }

    fn undefined(&self, pc: u64, insn: u64) -> String {
        format!("rl_mips_undefined(c, mem, UINT64_C({pc:#x}), UINT64_C({insn:#x}))")
    }

    fn monitor(&self) -> &'static str {
        "0"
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
    fn clone_continuations_in(&self, _: &relift_analyze::Function) -> Vec<u64> {
        Vec::new()
    }

    fn maps_executable_in(&self, _: &relift_analyze::Function) -> Option<u64> {
        None
    }

    fn raw(&self, module: &Module, pc: u64) -> u64 {
        self.word(module.bytes_at(pc).unwrap_or(&[]))
    }
}
