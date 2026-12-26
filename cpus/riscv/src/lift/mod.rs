//! Lifting RISC-V instructions to `relift-ir` with the templates generated
//! from sail-riscv (`cpus/riscv/gen`), and the template state `St` they run
//! against.
//!
//! A block is one 32-bit instruction. An exception the model raises on
//! every path (ECALL, EBREAK, an illegal CSR access, MRET in user mode)
//! ends the block with [`Flow::Trap`] of its cause: after ECALL execution
//! resumes at the next instruction, after any other at the instruction
//! itself. JAL and JALR that write a link register are calls, and JALR to
//! `x1` or `x5` without a link a return.

// coverage: linux/isa-rv64gc lui auipc jal jalr beq bne blt bge bltu bgeu lb lh lw lbu lhu sb sh sw
// coverage: linux/isa-rv64gc addi slti sltiu xori ori andi add sub sll slt sltu xor srl sra or and
// coverage: linux/isa-rv64gc fence ecall ebreak lwu ld sd slli srli srai addiw slliw srliw sraiw
// coverage: linux/isa-rv64gc addw subw sllw srlw sraw mul mulh mulhsu mulhu div divu rem remu
// coverage: linux/isa-rv64gc mulw divw divuw remw remuw csrrw csrrs csrrc csrrwi csrrsi csrrci fence.i
// coverage: linux/isa-rv32gc lui auipc jal jalr beq bne blt bge bltu bgeu lb lh lw lbu lhu sb sh sw
// coverage: linux/isa-rv32gc addi slti sltiu xori ori andi add sub sll slt sltu xor srl sra or and
// coverage: linux/isa-rv32gc fence ecall ebreak slli srli srai mul mulh mulhsu mulhu div divu rem remu
// coverage: linux/isa-rv32gc csrrw csrrs csrrc csrrwi csrrsi csrrci fence.i
mod generated;
pub mod rt;

use std::fmt;

use relift_ir::{Block, Builder, Exit, Flow, Next, Width};

use crate::decode::{self, Encoding};
use crate::{Profile, regs};
use rt::St;

/// The intrinsic FENCE.I calls: `()`.
pub const FENCE_I: &str = "riscv_fence_i";

/// The intrinsic a CSR read calls: `(csr)` gives the CSR's XLEN bits.
pub const CSR_READ: &str = "riscv_csr_read";

/// The intrinsic a CSR write calls: `(csr, value)`.
pub const CSR_WRITE: &str = "riscv_csr_write";

/// Why an instruction did not lift.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LiftError {
    /// No row of the profile takes the word.
    Reserved(u32),
    /// The encoding has no template on the profile.
    Unsupported(Encoding),
    /// The field values make the instruction undefined.
    Undefined(Encoding),
    /// The field values make it unpredictable.
    Unpredictable(Encoding),
    /// A template did something the state cannot express.
    Template(&'static str),
}

impl fmt::Display for LiftError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            LiftError::Reserved(w) => write!(f, "{w:#010x} is not an instruction of the profile"),
            LiftError::Unsupported(e) => write!(f, "{} has no template", e.name()),
            LiftError::Undefined(e) => write!(f, "{} is undefined", e.name()),
            LiftError::Unpredictable(e) => write!(f, "{} is unpredictable", e.name()),
            LiftError::Template(e) => f.write_str(e),
        }
    }
}

impl std::error::Error for LiftError {}

/// A generated template.
pub(crate) type GenFn = fn(u32, &mut Builder, &mut St) -> Result<(), LiftError>;

/// Whether `enc` has a template on `profile`.
pub fn has_template(profile: Profile, enc: Encoding) -> bool {
    generated::template(profile, enc).is_some()
}

/// One lifted instruction.
pub struct Lifted {
    /// The encoding.
    pub enc: Encoding,
    /// The block.
    pub block: Block,
    /// The cause of the exception the block always raises, if any.
    pub trap: Option<u32>,
}

/// The kind of transfer a block of `enc` with word `w` makes to `next`.
fn flow(enc: Encoding, w: u32, after: u64, next: &Next) -> Flow {
    let rd = (w >> 7) & 31;
    let rs1 = (w >> 15) & 31;
    let link = |r: u32| r == 1 || r == 5;
    match enc {
        Encoding::Jal | Encoding::Jalr if link(rd) => Flow::Call { ret: after },
        Encoding::Jalr if rd == 0 && link(rs1) && matches!(next, Next::Dynamic(_)) => Flow::Return,
        _ => Flow::Jump,
    }
}

/// Lifts the instruction `word` at `pc` on `profile`.
///
/// # Errors
///
/// The word is no instruction of the profile, or its encoding has no
/// template.
pub fn lift(profile: Profile, pc: u64, word: u32) -> Result<Lifted, LiftError> {
    let enc = decode::decode(word, profile).ok_or(LiftError::Reserved(word))?;
    let f = generated::template(profile, enc).ok_or(LiftError::Unsupported(enc))?;
    let xlen = profile.xlen();
    let mut b = Builder::new(regs::regs(xlen), Width::new(xlen), pc);
    let mut st = St::new(xlen, pc);
    f(word, &mut b, &mut st)?;
    let trap = st.trap();
    let after = st.next_pc() as u64;
    let (next, fl) = st.finish(&mut b).map_err(LiftError::Template)?;
    let fl = match fl {
        Flow::Jump => flow(enc, word, after, &next),
        t => t,
    };
    let block = b.finish(4, Exit { next, flow: fl });
    Ok(Lifted { enc, block, trap })
}
