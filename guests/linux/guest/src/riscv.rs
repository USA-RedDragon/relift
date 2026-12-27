//! The Linux guest frontend for freestanding RISC-V IM executables.

use relift_cpu_riscv::{Encoding, Profile, lift, regs};
use relift_guest::{Frontend, Home, IntrinsicSig, LiftFailure, ReturnLink};
use relift_ir::{Block, Flow, FpOp, Inst, Konst, Next, Op, Reg, RegFile, Value, Width};

const TRAP_PC: &str = "riscv.linux.trap_pc";
const INTRINSICS: &[IntrinsicSig] = &[
    IntrinsicSig {
        name: TRAP_PC,
        args: 1,
        result: false,
    },
    IntrinsicSig {
        name: relift_cpu_riscv::lift::FENCE_I,
        args: 0,
        result: false,
    },
];

/// Little-endian RISC-V integer code lifted by the Sail-generated frontend.
pub struct Riscv(pub Profile);

/// RV64IM userspace.
pub const RV64: Riscv = Riscv(Profile::Rv64IM);
/// RV32IM userspace.
pub const RV32: Riscv = Riscv(Profile::Rv32IM);

impl Frontend for Riscv {
    fn address_bits(&self) -> u32 {
        self.0.xlen()
    }
    fn granule(&self) -> u64 {
        4
    }

    fn regs(&self) -> RegFile {
        regs::regs(self.0.xlen())
    }

    fn stack_pointer(&self) -> Option<Reg> {
        Some(regs::x(2))
    }

    fn link_register(&self) -> Option<Reg> {
        Some(regs::x(1))
    }

    fn preserved(&self) -> Vec<Reg> {
        [2, 3, 4, 8, 9]
            .into_iter()
            .chain(18..28)
            .map(regs::x)
            .collect()
    }

    fn lift(&self, bytes: &[u8], pc: u64) -> Result<Block, LiftFailure> {
        let word = bytes.first_chunk::<4>().copied().map(u32::from_le_bytes);
        let word = word.filter(|_| pc & 3 == 0).ok_or_else(|| LiftFailure {
            insn: u64::from(word.unwrap_or(0)),
            message: format!("missing or unaligned RISC-V instruction at {pc:#x}"),
        })?;
        let lifted = lift(self.0, pc, word).map_err(|err| LiftFailure {
            insn: u64::from(word),
            message: err.to_string(),
        })?;
        match lifted.enc {
            Encoding::Csrrw
            | Encoding::Csrrs
            | Encoding::Csrrc
            | Encoding::Csrrwi
            | Encoding::Csrrsi
            | Encoding::Csrrci => Err(LiftFailure {
                insn: u64::from(word),
                message: "RISC-V userspace CSR access is not supported".into(),
            }),
            _ => {
                let mut block = lifted.block;
                if let (Flow::Trap(_), Next::Const(resume)) = (block.exit.flow, block.exit.next) {
                    let at =
                        Value(u32::try_from(block.insts.len()).expect("instruction IR fits u32"));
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
        }
    }

    fn abi_headers(&self) -> &'static [&'static str] {
        &["abi_riscv.h"]
    }

    fn home(&self, reg: Reg) -> Home {
        Home::Field(format!("c->x[{}]", reg.index()))
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        match (name, args) {
            (TRAP_PC, [pc]) => Some(format!("c->pc = {pc}")),
            (relift_cpu_riscv::lift::FENCE_I, []) => Some("rl_dmb_full()".into()),
            _ => None,
        }
    }

    fn intrinsic_list(&self) -> &'static [IntrinsicSig] {
        INTRINSICS
    }

    fn trap(&self, code: u32) -> String {
        format!("rl_riscv_trap(c, mem, {code}u)")
    }

    fn undefined(&self, pc: u64, insn: u64) -> String {
        format!("rl_riscv_undefined(c, mem, UINT64_C({pc:#x}), UINT64_C({insn:#x}))")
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
        code.checked_sub(relift_cpu_riscv::lift::rt::EXC_GUARD)
            .map(|cause| {
                format!("rl_riscv_fault(c, mem, {cause}u, UINT64_C({pc:#x}), UINT64_C({insn:#x}))")
            })
    }

    fn return_link(&self) -> Option<ReturnLink> {
        Some(ReturnLink {
            elsewhere: "rl_riscv_ret_elsewhere",
            host_deep: None,
        })
    }
}
