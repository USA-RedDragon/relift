//! Lifting IA-32 instructions to `relift-ir` from the templates generated
//! from the Sail x86 model (`cpus/x86/gen`). One instruction is one block.
//!
//! A fault the model raises always (an invalid opcode, `HLT` at CPL 3)
//! ends the block in a trap with code [`FAULT_BASE`] plus the vector and
//! EIP at the instruction; one it raises under a run-time condition (a
//! divide error) is an IR guard with the same code, before any effect.
//! `INT n` ends the block in a trap with code [`INT_BASE`] plus `n` and EIP
//! after the instruction.

mod generated;
mod hand;
pub mod rt;

use core::fmt;

use relift_ir::{Block, Builder, Exit, Flow, Next, Width};

use crate::decode::{DecodeError, Map, head};
use crate::regs;
use rt::{End, St};

/// Added to an exception vector to give its trap or guard code.
pub const FAULT_BASE: u32 = 0x100;

/// Added to the vector of `INT n` to give its trap code; `INT 0x80` is
/// `INT_BASE + 0x80`.
pub const INT_BASE: u32 = 0x200;

/// The trap code of `int 0x80`.
pub const TRAP_INT80: u32 = INT_BASE + 0x80;

/// The trap code of `SYSENTER`, with EIP after the instruction: the
/// guest layer's system call entry (relift recompiles user code, so the
/// model's switch to the kernel through the SYSENTER MSRs is the guest
/// layer's, not the CPU's).
pub const TRAP_SYSENTER: u32 = 0x300;

/// The intrinsic every trap block calls first: `x86.eip(eip)` records the
/// EIP the trap reports (at the instruction for a fault, after it for
/// `INT n` and `SYSENTER`) in the context.
pub const EIP: &str = "x86.eip";

/// The intrinsic of a segment register load: `x86.load_seg(seg, sel)`
/// (the model's segment number, ES CS SS DS FS GS, and the selector, both
/// 32 bits) gives the segment's new base. The guest layer resolves the
/// selector in its descriptor tables; a selector it refuses ends the run
/// with a pending fault.
pub const LOAD_SEG: &str = "x86.load_seg";

/// The intrinsic of a string instruction: `x86.str(spec, esi, edi, ecx, eax,
/// df)` runs every iteration the repeat prefix asks for (the model's
/// `exec_rep` loops on a run-time count, which one block cannot) and gives
/// how many it ran. Lifted code keeps registers in C locals between
/// instructions, so every register the runtime needs is an argument and
/// every result comes back as a value: [`STRV`] gives the last loaded value
/// (LODS) or the flags of the last compare. `spec` is
/// `kind | rep << 4 | size << 8` (see [`string`]).
pub const STR: &str = "x86.str";

/// `x86.strv(spec, esi, edi, n, eax, df)`: after [`STR`] ran `n`
/// iterations from the same registers, EAX as LODS leaves it, or the
/// compare's EFLAGS bits CF, PF, AF, ZF, SF and OF in their positions.
pub const STRV: &str = "x86.strv";

/// Why an instruction was not lifted.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LiftError {
    /// The bytes do not hold a whole instruction.
    Decode(DecodeError),
    /// The opcode has no template yet.
    NoTemplate(Map, u8),
    /// The model raises #UD for this form (lifted as a trap by
    /// [`lift_bytes`]).
    Undefined(generated::Encoding),
    /// The model leaves a value undefined at this site and no native
    /// measurement says what the CPU gives.
    Unmeasured(&'static str),
    /// The form of this template the generator could not build (one of a
    /// template's split cases).
    Unsupported(generated::Encoding),
    /// A combination `St` cannot express.
    Inexpressible(&'static str),
}

impl fmt::Display for LiftError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            LiftError::Decode(e) => write!(f, "{e:?}"),
            LiftError::NoTemplate(m, op) => write!(f, "no template for {m:?} {op:#04x}"),
            LiftError::Undefined(e) => write!(f, "{e:?} raises #UD"),
            LiftError::Unmeasured(s) => write!(f, "an unmeasured undefined value in {s}"),
            LiftError::Unsupported(e) => write!(f, "a form of {e:?} is not generated"),
            LiftError::Inexpressible(what) => write!(f, "{what} is not lifted"),
        }
    }
}

impl core::error::Error for LiftError {}

impl From<DecodeError> for LiftError {
    fn from(e: DecodeError) -> LiftError {
        LiftError::Decode(e)
    }
}

/// A generated template: emits the instruction's operations.
type GenFn = fn(u32, &mut Builder, &mut St<'_>) -> Result<(), LiftError>;

/// One lifted instruction.
#[derive(Clone, Debug)]
pub struct Lifted {
    /// The block.
    pub block: Block,
    /// The instruction length in bytes.
    pub len: u32,
}

/// The kind of transfer an instruction's branch is.
fn flow_of(map: Map, opcode: u8, modrm: u8, after: u64) -> Flow {
    let reg = (modrm >> 3) & 7;
    match (map, opcode) {
        (Map::Base, 0xE8) => Flow::Call { ret: after },
        (Map::Base, 0xFF) if reg == 2 => Flow::Call { ret: after },
        (Map::Base, 0xC3 | 0xC2) => Flow::Return,
        _ => Flow::Jump,
    }
}

/// Lifts the instruction at `pc` whose bytes start `bytes` (15 are enough
/// for any instruction).
///
/// # Errors
///
/// The bytes do not hold an instruction a template lifts.
pub fn lift_bytes(bytes: &[u8], pc: u32) -> Result<Lifted, LiftError> {
    let h = head(bytes)?;
    let map = h.map();
    if map == Map::M0f && h.opcode() == 0x34 && h.prefixes == 0 {
        return Ok(trap(pc, 2, pc.wrapping_add(2), TRAP_SYSENTER));
    }
    if map == Map::M0f
        && matches!(h.opcode(), 0xA4 | 0xA5 | 0xAC | 0xAD)
        && h.word & crate::decode::word::OPSIZE != 0
    {
        return Err(LiftError::Unmeasured(
            "16-bit SHLD or SHRD (flags past a count of 16)",
        ));
    }
    if map == Map::Base && matches!(h.opcode(), 0xA4..=0xA7 | 0xAA..=0xAF) {
        return string(&h, pc);
    }
    let hand = if map == Map::Base {
        hand::template(h.opcode())
    } else {
        None
    };
    let template = match hand {
        Some(t) => t,
        None => generated::template(map as u8, h.opcode())
            .ok_or(LiftError::NoTemplate(map, h.opcode()))?,
    };
    let mut b = Builder::new(regs::regs(), Width::W32, u64::from(pc));
    let mut st = St::new(bytes, h, pc);
    match template(h.word, &mut b, &mut st) {
        Ok(()) => {}
        Err(LiftError::Undefined(_)) => return Ok(trap_ud(bytes, pc, h.after_opcode)),
        Err(e) => return Err(e),
    }
    let fin = st.finish(&mut b).map_err(LiftError::Inexpressible)?;
    let after = u64::from(pc.wrapping_add(fin.len));
    match fin.end {
        End::Fault(_) => eip(&mut b, pc),
        End::Int(_) => eip(&mut b, pc.wrapping_add(fin.len)),
        End::Normal => {}
    }
    let flow = match fin.end {
        End::Fault(v) => Flow::Trap(FAULT_BASE + u32::from(v)),
        End::Int(n) => Flow::Trap(INT_BASE + u32::from(n)),
        End::Normal => match fin.next {
            Next::Const(n) if n == after => Flow::Jump,
            _ => flow_of(map, h.opcode(), h.modrm(), after),
        },
    };
    let block = b.finish(
        fin.len,
        Exit {
            next: fin.next,
            flow,
        },
    );
    Ok(Lifted {
        block: relift_ir::opt::dce_unused_loads(&block),
        len: fin.len,
    })
}

/// The string instructions MOVS, CMPS, STOS, LODS and SCAS, with an
/// optional F3 (REP, REPE) or F2 (REPNE; the model repeats the others by the
/// count alone) prefix, as one block over the [`STR`] intrinsic. Segment
/// overrides and the address-size prefix are not lifted.
fn string(h: &crate::decode::Head, pc: u32) -> Result<Lifted, LiftError> {
    use crate::decode::word;
    use relift_ir::BinOp;
    if h.word & word::ADSIZE != 0 || h.seg().is_some() || h.word & word::LOCK != 0 {
        return Err(LiftError::Inexpressible(
            "a string instruction with a segment, address-size or lock prefix",
        ));
    }
    let op = h.opcode();
    let size: u32 = if op & 1 == 0 {
        1
    } else if h.word & word::OPSIZE != 0 {
        2
    } else {
        4
    };
    let kind: u32 = match op {
        0xA4 | 0xA5 => 0,
        0xAA | 0xAB => 1,
        0xAC | 0xAD => 2,
        0xA6 | 0xA7 => 3,
        _ => 4,
    };
    let rep: u32 = if h.word & word::REPNE != 0 {
        2
    } else {
        u32::from(h.word & word::REP != 0)
    };
    let len = h.after_opcode as u32;
    let after = pc.wrapping_add(len);
    let mut b = Builder::new(regs::regs(), Width::W32, u64::from(pc));
    let (esi, edi, ecx) = (b.get(regs::ESI), b.get(regs::EDI), b.get(regs::ECX));
    let eax = b.get(regs::EAX);
    let spec = b.konst(Width::W32, u128::from(kind | rep << 4 | size << 8));
    let df = b.get(regs::DF);
    let df32 = b.zext(df, Width::W32);
    let n = b.intrinsic(STR, &[spec, esi, edi, ecx, eax, df32], Some(Width::W32));
    let sz = b.konst(Width::W32, u128::from(size));
    let bytes = b.bin(BinOp::Mul, n, sz);
    let zero = b.konst(Width::W32, 0);
    let back = b.sub(zero, bytes);
    let delta = b.select(df, back, bytes);
    if matches!(kind, 0 | 2 | 3) {
        let v = b.add(esi, delta);
        b.set(regs::ESI, v);
    }
    if matches!(kind, 0 | 1 | 3 | 4) {
        let v = b.add(edi, delta);
        b.set(regs::EDI, v);
    }
    if rep != 0 {
        let v = b.sub(ecx, n);
        b.set(regs::ECX, v);
    }
    if kind == 2 {
        let v = b.intrinsic(STRV, &[spec, esi, edi, n, eax, df32], Some(Width::W32));
        b.set(regs::EAX, v);
    }
    if kind >= 3 {
        let fl = b.intrinsic(STRV, &[spec, esi, edi, n, eax, df32], Some(Width::W32));
        let ran = b.cmp(relift_ir::CmpOp::Ne, n, zero);
        for (bit, reg) in [
            (0, regs::CF),
            (2, regs::PF),
            (4, regs::AF),
            (6, regs::ZF),
            (7, regs::SF),
            (11, regs::OF),
        ] {
            let new = b.extract(fl, bit, Width::W1);
            let old = b.get(reg);
            let v = b.select(ran, new, old);
            b.set(reg, v);
        }
    }
    let block = b.finish(
        len,
        Exit {
            next: Next::Const(u64::from(after)),
            flow: Flow::Jump,
        },
    );
    Ok(Lifted { block, len })
}

/// The block of an instruction the model raises #UD for: a trap with EIP
/// at the instruction. Its length covers the prefixes and opcode.
fn trap_ud(_bytes: &[u8], pc: u32, len: usize) -> Lifted {
    trap(pc, len as u32, pc, FAULT_BASE + 6)
}

/// A block of `len` bytes that only traps with `code`, EIP `eip`, and goes
/// on at `eip`.
fn trap(pc: u32, len: u32, eip_at: u32, code: u32) -> Lifted {
    let mut b = Builder::new(regs::regs(), Width::W32, u64::from(pc));
    eip(&mut b, eip_at);
    let block = b.finish(
        len,
        Exit {
            next: Next::Const(u64::from(eip_at)),
            flow: Flow::Trap(code),
        },
    );
    Lifted { block, len }
}

/// Calls [`EIP`] with `at`.
fn eip(b: &mut Builder, at: u32) {
    let k = b.konst(Width::W32, u128::from(at));
    b.intrinsic(EIP, &[k], None);
}
