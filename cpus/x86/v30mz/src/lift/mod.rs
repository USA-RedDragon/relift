//! Lifting V30MZ instructions to `relift-ir` from the templates generated
//! from the Sail model (`cpus/x86/v30mz/sail/v30mz.sail`).
//!
//! A block address is CS:IP as `CS << 16 | IP`; one instruction, its
//! prefixes included, is one block, with two kinds of synthetic address:
//!
//! * An instruction whose taken path of a run-time condition makes bus
//!   accesses (INTO, BOUND, a division that faults, a repeated string
//!   instruction with CX not 0) is two blocks: the part up to the decision,
//!   and a continuation for the taken case at the instruction's address
//!   plus [`HALF`], because the IR has no conditional store.
//! * An interrupt entry (vector `n`, 0 to 255) is the block at [`ENTRY`]
//!   plus `n`; it reads the IP it returns to from
//!   [`regs::RET`](crate::regs::RET), which the runtime stores first, with
//!   CS still the interrupted code segment.
//!
//! Memory accesses are `IoLoad` and `IoStore` operations of one byte, of
//! kind `Any`, at the 20-bit address `segment * 16 + offset`, so the
//! guest's [`IoMap`] decides whether one reaches a device; a word is two
//! bytes, the second at the offset plus 1 within the segment. Port
//! accesses are of kind `Device` at [`PORTS`] plus the port. Before each
//! byte the clock is charged in the clocks ares counts before it, then the
//! intrinsic [`BUS`] or [`PORT`] adds the clocks of the bus, which depend
//! on the address; the rest of the model's clocks come at the end.
//!
//! Control transfers end in a sync point, and so do `HLT` and the
//! instructions that write IE; other instructions follow the
//! [`SyncPolicy`]. A repeated string instruction branches back to its first
//! prefix with a sync point, where ares takes interrupts too.

#[path = "generated/v30mz.rs"]
mod generated;
mod rt;

use core::fmt;

use relift_ir::{Block, Builder, Exit, Flow, IoMap, Next, Op, Width, classify_io};

use crate::decode::{DecodeError, Group, Prefix, Profile, decode_for};
use crate::regs;
use rt::{MAX_LEN, St};

/// A generated template.
pub(crate) type GenFn = fn(u32, &mut Builder, &mut St) -> Result<(), rt::LiftError>;

/// Added to the address of an instruction that is two blocks to name the
/// block of its taken case.
pub const HALF: u64 = 1 << 32;

/// The address of the interrupt entry blocks: [`ENTRY`] plus the vector.
pub const ENTRY: u64 = 2 << 32;

/// The address of port 0 in the space of `IoLoad` and `IoStore`, above the
/// 1 MiB of memory.
pub const PORTS: u32 = 0x10_0000;

/// The intrinsic `HLT` calls once its clocks are charged: `()`. The
/// per-CPU layer waits until an interrupt is taken; the block goes on to
/// the instruction after `HLT`.
pub const HALT: &str = "v30mz_halt";

/// The clocks of a memory byte access, just before it: `(addr, second)`,
/// the 20-bit address and 1 for a word's second byte. The per-CPU layer
/// charges the speed of the address, and for a second byte only when the
/// bus there is 8 bits wide or the byte's address is even (ares' rule).
pub const BUS: &str = "v30mz_bus";

/// The same for a port: `(PORTS + port, second)`, by the port's width and
/// speed.
pub const PORT: &str = "v30mz_port";

/// Where a block's sync point goes, besides control transfers, `HLT` and
/// the instructions that write IE.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum SyncPolicy {
    /// Nowhere else: interrupts are taken at the end of each basic block.
    Blocks,
    /// Also after each instruction that stores to something that may be a
    /// device, or writes a port.
    #[default]
    IoStores,
    /// After every instruction: exact interrupt timing.
    Every,
}

/// What lifting needs to know besides the instruction.
#[derive(Clone, Debug)]
pub struct Options {
    /// Which addresses are memory and which reach a device.
    pub map: IoMap,
    /// Where sync points go.
    pub sync: SyncPolicy,
}

impl Options {
    /// The default policy over `map`.
    pub fn new(map: IoMap) -> Options {
        Options {
            map,
            sync: SyncPolicy::default(),
        }
    }
}

/// Why an instruction was not lifted.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LiftError {
    /// The bytes end inside an instruction, or it has too many prefixes.
    Decode(DecodeError),
    /// An opcode without a template.
    Undefined(Group, u8),
    /// A combination the templates cannot express.
    Unsupported(&'static str),
    /// A synthetic address that names no block.
    Address(u64),
}

impl fmt::Display for LiftError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            LiftError::Decode(e) => e.fmt(f),
            LiftError::Undefined(g, c) => write!(f, "opcode {c:#04x} of {g:?} is not defined"),
            LiftError::Unsupported(what) => write!(f, "{what} is not lifted"),
            LiftError::Address(a) => write!(f, "{a:#x} names no block"),
        }
    }
}

impl core::error::Error for LiftError {}

impl From<DecodeError> for LiftError {
    fn from(e: DecodeError) -> LiftError {
        LiftError::Decode(e)
    }
}

/// Whether the opcode byte `code` of `group` has a generated template.
pub fn has_template(group: Group, code: u8) -> bool {
    generated::template(group as u8, code).is_some()
}

/// One lifted block.
pub struct Lifted {
    /// The block.
    pub block: Block,
    /// The instruction length in bytes, prefixes included (0 for an entry
    /// or a taken half).
    pub len: u32,
}

struct Insn {
    profile: Profile,
    available: usize,
    group: Group,
    code: u8,
    bytes: [u8; MAX_LEN],
    cs: u16,
    ip: u16,
    pre: Prefix,
}

fn run(i: &Insn, taken: bool) -> Result<Lifted, LiftError> {
    let template = match i.profile {
        Profile::V30mz => generated::template(i.group as u8, i.code),
        Profile::V30 => generated::v30::template(i.group as u8, i.code),
    }
    .ok_or(LiftError::Undefined(i.group, i.code))?;
    let opcode_len = if i.group == Group::Nec { 2 } else { 1 };
    let at = u64::from(i.cs) << 16 | u64::from(i.ip);
    let elapsed = if taken {
        let mut probe = Builder::new(i.profile.regs(), Width::W32, at);
        let mut st = St::new(i.bytes, i.cs, i.ip, i.pre, opcode_len, false, 0);
        template(u32::from(i.code), &mut probe, &mut st)
            .map_err(|_| LiftError::Undefined(i.group, i.code))?;
        st.finish(&mut probe)
            .map_err(LiftError::Unsupported)?
            .elapsed
    } else {
        0
    };
    let mut b = Builder::new(i.profile.regs(), Width::W32, at);
    let mut st = St::new(i.bytes, i.cs, i.ip, i.pre, opcode_len, taken, elapsed);
    template(u32::from(i.code), &mut b, &mut st)
        .map_err(|_| LiftError::Undefined(i.group, i.code))?;
    let fin = st.finish(&mut b).map_err(LiftError::Unsupported)?;
    let entry = i.group == Group::Accept;
    if i.profile == Profile::V30 && !entry && fin.len as usize > i.available {
        return Err(DecodeError::Short.into());
    }
    let len = if taken || entry { 0 } else { fin.len };
    let mut block = b.finish(
        len,
        Exit {
            next: fin.next,
            flow: if entry { Flow::Jump } else { fin.flow },
        },
    );
    if taken {
        block.pc = HALF | at;
    }
    Ok(Lifted { block, len })
}

/// Places the sync point of `block` and classifies its accesses.
fn finish(mut l: Lifted, opts: &Options, half: bool, control: bool) -> Lifted {
    let mut block = relift_ir::dce(&classify_io(&l.block, &opts.map));
    let ie = block
        .insts
        .iter()
        .any(|i| matches!(i.op, Op::Set(r, _) if r == regs::IE));
    let stores = || {
        block
            .insts
            .iter()
            .any(|i| matches!(&i.op, Op::IoStore { .. }))
    };
    let sync = !half
        && (control
            || ie
            || match opts.sync {
                SyncPolicy::Blocks => false,
                SyncPolicy::IoStores => stores(),
                SyncPolicy::Every => true,
            });
    if sync {
        block.insts.push(relift_ir::Inst {
            op: Op::Sync,
            width: None,
        });
    }
    l.block = block;
    l
}

/// Lifts the block at `pc` as the frontend does: `CS << 16 | IP` is the
/// instruction there (from its first prefix byte); that plus [`HALF`] is
/// the taken continuation of an instruction that is two blocks; [`ENTRY`]
/// plus `n` is interrupt entry `n`. `bytes` start at the instruction (any
/// for an entry); sixteen are enough for any instruction.
///
/// # Errors
///
/// The bytes are not an instruction, the opcode is undefined, or the
/// address names no block.
pub fn lift_bytes(bytes: &[u8], pc: u64, opts: &Options) -> Result<Lifted, LiftError> {
    lift_bytes_for(Profile::V30mz, bytes, pc, opts)
}

/// Lifts one block in the selected CPU profile, with the address convention of [`lift_bytes`].
///
/// # Errors
/// The instruction is truncated, undefined, unsupported, or the address names no block.
pub fn lift_bytes_for(
    profile: Profile,
    bytes: &[u8],
    pc: u64,
    opts: &Options,
) -> Result<Lifted, LiftError> {
    if pc & !0xFFFF_FFFF == ENTRY {
        let code = u8::try_from(pc & 0xFFFF_FFFF).map_err(|_| LiftError::Address(pc))?;
        let i = Insn {
            profile,
            available: MAX_LEN,
            group: Group::Accept,
            code,
            bytes: [0; MAX_LEN],
            cs: 0,
            ip: 0,
            pre: Prefix::default(),
        };
        let mut l = finish(run(&i, false)?, opts, false, true);
        l.block.pc = pc;
        return Ok(l);
    }
    let taken = match pc & !0xFFFF_FFFF {
        0 => false,
        HALF => true,
        _ => return Err(LiftError::Address(pc)),
    };
    let (pre, code) = decode_for(profile, bytes)?;
    let (group, code) = match (profile, code) {
        (Profile::V30, 0x0F) => {
            let at = usize::from(pre.len) + 1;
            let &code = bytes.get(at).ok_or(DecodeError::Short)?;
            if code == 0xFF {
                bytes.get(at + 1).ok_or(DecodeError::Short)?;
                return Err(LiftError::Unsupported("BRKEM (8080 emulation mode)"));
            }
            if matches!(code, 0x31 | 0x33 | 0x39 | 0x3B)
                && bytes.get(at + 1).ok_or(DecodeError::Short)? & 0xC0 != 0xC0
            {
                return Err(LiftError::Unsupported("INS/EXT with a nonregister ModRM"));
            }
            (Group::Nec, code)
        }
        (Profile::V30, 0x66 | 0x67) => return Err(LiftError::Unsupported("NEC FPO")),
        _ => (Group::Base, code),
    };
    let mut window = [0u8; MAX_LEN];
    for (w, b) in window.iter_mut().zip(bytes) {
        *w = *b;
    }
    let i = Insn {
        profile,
        available: bytes.len(),
        group,
        code,
        bytes: window,
        cs: (pc >> 16) as u16,
        ip: pc as u16,
        pre,
    };
    let real = pc & 0xFFFF_FFFF;
    let plain = run(&i, false)?;
    let is_half =
        matches!(plain.block.exit.next, Next::Select { taken, .. } if taken == HALF | real);
    if taken && !is_half {
        return Err(LiftError::Address(pc));
    }
    let l = if taken { run(&i, true)? } else { plain };
    let after = (real & !0xFFFF) | (real.wrapping_add(u64::from(l.len)) & 0xFFFF);
    let control = l
        .block
        .insts
        .iter()
        .any(|i| matches!(&i.op, Op::Intrinsic(c) if c.name == HALT))
        || !matches!(l.block.exit.flow, Flow::Jump)
        || !matches!(l.block.exit.next, Next::Const(n) if n == after);
    Ok(finish(l, opts, is_half && !taken, control))
}
