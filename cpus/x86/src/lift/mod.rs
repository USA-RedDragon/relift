//! Lifting IA-32 and x86-64 instructions to `relift-ir` from the templates
//! generated from the Sail x86 model (`cpus/x86/gen`): `generated` for
//! 32-bit code, `generated64` for 64-bit mode. One instruction is one
//! block.
//!
//! A fault the model raises always (an invalid opcode, `HLT` at CPL 3)
//! ends the block in a trap with code [`FAULT_BASE`] plus the vector and
//! EIP at the instruction; one it raises under a run-time condition (a
//! divide error) is an IR guard with the same code, before any effect.
//! `INT n` ends the block in a trap with code [`INT_BASE`] plus `n` and EIP
//! after the instruction. In 64-bit mode the address is RIP, 64 bits, and
//! `SYSCALL` traps with [`TRAP_SYSCALL`].

pub mod fp;
mod generated;
mod generated64;
mod hand;
pub mod rt;

use core::fmt;

use relift_ir::{Block, Builder, CmpOp, Exit, Flow, Next, Reg, Width};

use crate::decode::{DecodeError, Map, Mode, head_in, word};
use crate::{regs, regs64};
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

/// The trap code of `SYSCALL` in 64-bit mode, with RIP after the
/// instruction: the guest layer's system call entry. The runtime gives RCX
/// the return address and R11 RFLAGS before the guest layer sees it, as
/// the instruction does.
pub const TRAP_SYSCALL: u32 = 0x301;

/// The guard code of an instruction with floating-point operations run while
/// MXCSR (for SSE) or the x87 control word unmasks an exception: the block
/// starts with this guard, as an exception raised in the middle would have
/// to undo the effects before it; relift does not lift unmasked
/// floating-point exceptions yet, and the runtime stops there.
pub const TRAP_FP_UNMASKED: u32 = 0x302;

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

/// The intrinsic of `RDTSC`: `x86.rdtsc()` gives the 64-bit time stamp
/// counter, which the runtime reads from the host's monotonic clock (a guest
/// can only use it to measure time, never to know a fixed value).
pub const RDTSC: &str = "x86.rdtsc";

/// The intrinsic of `CPUID`: `x86.cpuid(leaf, subleaf, reg)` gives register
/// `reg` (0 EAX, 1 EBX, 2 ECX, 3 EDX) of the answer the runtime reports for
/// the leaf, the same on every host so a lifted program sees one CPU.
pub const CPUID: &str = "x86.cpuid";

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
    /// The model raises #UD for this 64-bit mode form.
    Undefined64(generated64::Encoding),
    /// The model leaves a value undefined at this site and no native
    /// measurement says what the CPU gives.
    Unmeasured(&'static str),
    /// The form of this template the generator could not build (one of a
    /// template's split cases).
    Unsupported(generated::Encoding),
    /// The form of this 64-bit mode template the generator could not build.
    Unsupported64(generated64::Encoding),
    /// A combination `St` cannot express.
    Inexpressible(&'static str),
}

impl fmt::Display for LiftError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            LiftError::Decode(e) => write!(f, "{e:?}"),
            LiftError::NoTemplate(m, op) => write!(f, "no template for {m:?} {op:#04x}"),
            LiftError::Undefined(e) => write!(f, "{e:?} raises #UD"),
            LiftError::Undefined64(e) => write!(f, "{e:?} raises #UD in 64-bit mode"),
            LiftError::Unmeasured(s) => write!(f, "an unmeasured undefined value in {s}"),
            LiftError::Unsupported(e) => write!(f, "a form of {e:?} is not generated"),
            LiftError::Unsupported64(e) => {
                write!(f, "a 64-bit mode form of {e:?} is not generated")
            }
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
type GenFn = fn(u64, &mut Builder, &mut St<'_>) -> Result<(), LiftError>;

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

/// Lifts the 32-bit instruction at `pc` whose bytes start `bytes` (15
/// are enough for any instruction).
///
/// # Errors
///
/// The bytes do not hold an instruction a template lifts.
pub fn lift_bytes(bytes: &[u8], pc: u32) -> Result<Lifted, LiftError> {
    lift_in(bytes, u64::from(pc), Mode::Protected)
}

/// Lifts the 64-bit mode instruction at `pc` whose bytes start `bytes`.
///
/// # Errors
///
/// The bytes do not hold an instruction a template lifts.
pub fn lift_bytes64(bytes: &[u8], pc: u64) -> Result<Lifted, LiftError> {
    lift_in(bytes, pc, Mode::Long)
}

/// Lifts the instruction at `pc` in `mode`.
///
/// # Errors
///
/// The bytes do not hold an instruction a template lifts.
pub fn lift_in(bytes: &[u8], pc: u64, mode: Mode) -> Result<Lifted, LiftError> {
    let h = head_in(bytes, mode)?;
    let map = h.map();
    let long = mode == Mode::Long;
    let at = |n: u32| wrap(mode, pc.wrapping_add(u64::from(n)));
    if map == Map::M0f && h.opcode() == 0x31 && h.prefixes == 0 && !long {
        let mut b = builder(mode, pc);
        let t = b.intrinsic(RDTSC, &[], Some(Width::W64));
        let lo = b.trunc(t, Width::W32);
        let hi = b.extract(t, 32, Width::W32);
        b.set(regs::EAX, lo);
        b.set(regs::EDX, hi);
        let block = b.finish(
            2,
            Exit {
                next: Next::Const(at(2)),
                flow: Flow::Jump,
            },
        );
        return Ok(Lifted { block, len: 2 });
    }
    if map == Map::M0f && h.opcode() == 0xa2 && h.prefixes == 0 && !long {
        let mut b = builder(mode, pc);
        let (leaf, sub) = (b.get(regs::EAX), b.get(regs::ECX));
        let mut out = Vec::new();
        for r in 0..4u64 {
            let n = b.konst(Width::W32, u128::from(r));
            out.push(b.intrinsic(CPUID, &[leaf, sub, n], Some(Width::W32)));
        }
        b.set(regs::EAX, out[0]);
        b.set(regs::EBX, out[1]);
        b.set(regs::ECX, out[2]);
        b.set(regs::EDX, out[3]);
        let block = b.finish(
            2,
            Exit {
                next: Next::Const(at(2)),
                flow: Flow::Jump,
            },
        );
        return Ok(Lifted { block, len: 2 });
    }
    if map == Map::M0f && h.opcode() == 0x34 && h.prefixes == 0 && !long {
        return Ok(trap(mode, pc, 2, at(2), TRAP_SYSENTER));
    }
    if map == Map::M0f && h.opcode() == 0x05 && h.prefixes == 0 && long {
        return Ok(trap(mode, pc, 2, at(2), TRAP_SYSCALL));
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
    let hand = if map == Map::Base && !long {
        hand::template(h.opcode())
    } else {
        None
    };
    let template = match hand {
        Some(t) => t,
        None if long => generated64::template(map as u8, h.opcode())
            .ok_or(LiftError::NoTemplate(map, h.opcode()))?,
        None => generated::template(map as u8, h.opcode())
            .ok_or(LiftError::NoTemplate(map, h.opcode()))?,
    };
    let run = |len: Option<usize>, units: u8| {
        let mut b = builder(mode, pc);
        if units != 0 {
            fp_guard(&mut b, mode, units);
        }
        let mut st = match len {
            Some(n) => St::with_len(bytes, h, pc, n),
            None => St::new(bytes, h, pc),
        };
        template(h.word, &mut b, &mut st).map(|()| (b, st))
    };
    let (mut b, mut st) = match run(None, 0) {
        Ok(x) => x,
        Err(LiftError::Undefined(_) | LiftError::Undefined64(_)) => {
            return Ok(trap_ud(mode, pc, h.after_opcode));
        }
        Err(e) => return Err(e),
    };
    if let Some(used) = st.rip_relative() {
        let len = st.finish_len();
        if len != used {
            (b, st) = run(Some(len), 0)?;
        }
    }
    if st.fp_units != 0 {
        let len = st.rip_relative().map(|_| st.finish_len());
        (b, st) = run(len, st.fp_units)?;
    }
    let fin = st.finish(&mut b).map_err(LiftError::Inexpressible)?;
    let after = at(fin.len);
    match fin.end {
        End::Fault(_) => eip(&mut b, mode, pc),
        End::Int(_) => eip(&mut b, mode, after),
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

/// `a` in the address width of `mode`.
fn wrap(mode: Mode, a: u64) -> u64 {
    match mode {
        Mode::Protected => a & 0xFFFF_FFFF,
        Mode::Long => a,
    }
}

/// A builder over the register file of `mode`.
fn builder(mode: Mode, pc: u64) -> Builder {
    match mode {
        Mode::Protected => Builder::new(regs::regs(), Width::W32, pc),
        Mode::Long => Builder::new(regs64::regs(), Width::W64, pc),
    }
}

/// The string instructions MOVS, CMPS, STOS, LODS and SCAS, with an
/// optional F3 (REP, REPE) or F2 (REPNE; the model repeats the others by the
/// count alone) prefix, as one block over the [`STR`] intrinsic. Segment
/// overrides and the address-size prefix are not lifted.
fn string(h: &crate::decode::Head, pc: u64) -> Result<Lifted, LiftError> {
    use relift_ir::BinOp;
    let long = h.mode == Mode::Long;
    if h.word & word::ADSIZE != 0 || h.seg().is_some() || h.word & word::LOCK != 0 {
        return Err(LiftError::Inexpressible(
            "a string instruction with a segment, address-size or lock prefix",
        ));
    }
    let op = h.opcode();
    let size: u32 = if op & 1 == 0 {
        1
    } else if h.rex(word::REX_W) {
        8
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
    let mode = h.mode;
    let after = wrap(mode, pc.wrapping_add(u64::from(len)));
    let mut b = builder(mode, pc);
    let (rax, rsi, rdi, rcx, aw) = if long {
        (
            regs64::RAX,
            regs64::RSI,
            regs64::RDI,
            regs64::RCX,
            Width::W64,
        )
    } else {
        (regs::EAX, regs::ESI, regs::EDI, regs::ECX, Width::W32)
    };
    let flag = |r: Reg, r64: Reg| if long { r64 } else { r };
    let (esi, edi, ecx) = (b.get(rsi), b.get(rdi), b.get(rcx));
    let eax = b.get(rax);
    let spec = b.konst(Width::W32, u128::from(kind | rep << 4 | size << 8));
    let df = b.get(flag(regs::DF, regs64::DF));
    let dfw = b.zext(df, aw);
    let n = b.intrinsic(STR, &[spec, esi, edi, ecx, eax, dfw], Some(aw));
    let sz = b.konst(aw, u128::from(size));
    let bytes = b.bin(BinOp::Mul, n, sz);
    let zero = b.konst(aw, 0);
    let back = b.sub(zero, bytes);
    let delta = b.select(df, back, bytes);
    if matches!(kind, 0 | 2 | 3) {
        let v = b.add(esi, delta);
        b.set(rsi, v);
    }
    if matches!(kind, 0 | 1 | 3 | 4) {
        let v = b.add(edi, delta);
        b.set(rdi, v);
    }
    if rep != 0 {
        let v = b.sub(ecx, n);
        b.set(rcx, v);
    }
    if kind == 2 {
        let v = b.intrinsic(STRV, &[spec, esi, edi, n, eax, dfw], Some(aw));
        b.set(rax, v);
    }
    if kind >= 3 {
        let fl = b.intrinsic(STRV, &[spec, esi, edi, n, eax, dfw], Some(aw));
        let ran = b.cmp(relift_ir::CmpOp::Ne, n, zero);
        for (bit, reg, reg64) in [
            (0, regs::CF, regs64::CF),
            (2, regs::PF, regs64::PF),
            (4, regs::AF, regs64::AF),
            (6, regs::ZF, regs64::ZF),
            (7, regs::SF, regs64::SF),
            (11, regs::OF, regs64::OF),
        ] {
            let reg = flag(reg, reg64);
            let new = b.extract(fl, bit, Width::W1);
            let old = b.get(reg);
            let v = b.select(ran, new, old);
            b.set(reg, v);
        }
    }
    let block = b.finish(
        len,
        Exit {
            next: Next::Const(after),
            flow: Flow::Jump,
        },
    );
    Ok(Lifted { block, len })
}

/// The block of an instruction the model raises #UD for: a trap with EIP
/// at the instruction. Its length covers the prefixes and opcode.
fn trap_ud(mode: Mode, pc: u64, len: usize) -> Lifted {
    trap(mode, pc, len as u32, pc, FAULT_BASE + 6)
}

/// A block of `len` bytes that only traps with `code`, EIP `eip`, and goes
/// on at `eip`.
fn trap(mode: Mode, pc: u64, len: u32, eip_at: u64, code: u32) -> Lifted {
    let mut b = builder(mode, pc);
    eip(&mut b, mode, eip_at);
    let block = b.finish(
        len,
        Exit {
            next: Next::Const(eip_at),
            flow: Flow::Trap(code),
        },
    );
    Lifted { block, len }
}

/// The guard of [`TRAP_FP_UNMASKED`] for the units `units` uses (bit 0
/// SSE, bit 1 x87).
fn fp_guard(b: &mut Builder, mode: Mode, units: u8) {
    let (mxcsr, fcw) = match mode {
        Mode::Protected => (regs::MXCSR, regs::FCW),
        Mode::Long => (crate::regs64::MXCSR, crate::regs64::FCW),
    };
    let mut cond = b.konst(Width::W1, 0);
    for (bit, reg, mask) in [(1u8, mxcsr, 0x1F80u128), (2, fcw, 0x3F)] {
        if units & bit == 0 {
            continue;
        }
        let v = b.get(reg);
        let w = b.width(v);
        let m = b.konst(w, mask);
        let masked = b.and(v, m);
        let open = b.cmp(CmpOp::Ne, masked, m);
        cond = b.or(cond, open);
    }
    b.guard(cond, TRAP_FP_UNMASKED);
}

/// Calls [`EIP`] with `at`, 32 bits in 32-bit code and 64 in 64-bit mode.
fn eip(b: &mut Builder, mode: Mode, at: u64) {
    let w = match mode {
        Mode::Protected => Width::W32,
        Mode::Long => Width::W64,
    };
    let k = b.konst(w, u128::from(at));
    b.intrinsic(EIP, &[k], None);
}
