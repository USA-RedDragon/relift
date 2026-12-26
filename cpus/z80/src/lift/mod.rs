//! Lifting Z80 instructions to `relift-ir` from the templates generated
//! from the Sail model (`cpus/z80/sail/z80.sail`).
//!
//! One instruction is one block, with two kinds of synthetic address:
//!
//! * A conditional `CALL` or `RET` is two blocks: the part up to the
//!   decision, and a continuation for the taken case at the instruction's
//!   address plus [`HALF`], because the IR has no conditional store or pop.
//! * An interrupt entry (NMI, IM 0 with 0xFF on the bus, IM 1, IM 2) is the
//!   block at [`ENTRY`] plus [`Entry`]; it reads the address it returns to
//!   from [`regs::PC`](crate::regs::PC), which the runtime stores first.
//!
//! The data accesses are `IoLoad` and `IoStore` operations of kind `Any`,
//! so the guest's [`IoMap`] decides (at lift time for a constant address)
//! whether one reaches a device; port accesses are the intrinsics
//! [`PORT_IN`] and [`PORT_OUT`]. The clock is charged in T-states up to the
//! start of each access's machine cycle before the access, and the rest at
//! the end. `EI`'s delay is the model's `EIDelay` register: the runtime
//! takes no maskable interrupt while it is set.
//!
//! Control transfers end in a sync point, and so do `HALT` and the
//! instructions that set IFF1, which call [`IFF`] with the new value just
//! before it; other instructions follow the [`SyncPolicy`].

mod generated;
mod generated_r800;
mod rt;
mod tab;

use core::fmt;
use std::sync::OnceLock;

use relift_ir::{Block, Builder, Exit, Flow, IoMap, Op, RegDecl, RegFile, Width, classify_io};

use crate::decode::{DecodeError, Group, Variant, decode};
use crate::regs;
use rt::St;

/// Added to the address of a conditional `CALL` or `RET` to name the block of
/// its taken case. The low 16 bits are the address of the instruction.
pub const HALF: u64 = 0x1_0000;

/// The address of the interrupt entry blocks: [`ENTRY`] plus the
/// [`Entry`].
pub const ENTRY: u64 = 0x2_0000;

/// The intrinsic of an I/O port read: `(port) -> byte`, the port a 16-bit
/// value (the Z80 drives the whole address bus).
pub const PORT_IN: &str = "z80_in";

/// The intrinsic of an I/O port write: `(port, byte)`.
pub const PORT_OUT: &str = "z80_out";

/// The intrinsic `HALT` calls once its T-states are charged: `(iff1, r) -> r`.
/// The per-CPU layer waits until an interrupt can be taken (`iff1` tells
/// whether a maskable one can) while the CPU runs NOPs, which count in R,
/// and gives the R after them; the block goes on to the instruction after
/// `HALT`.
pub const HALT: &str = "z80_halt";

/// The intrinsic that tells the per-CPU layer the value an instruction gives
/// IFF1 (`EI`, `DI`, `RETI`, `RETN` and the interrupt entries): `(iff1)`.
/// It comes just before the sync point that ends such a block, so the layer
/// can end the clock's budget when a maskable interrupt has become
/// deliverable, and stop it from being ended by one that cannot be taken.
pub const IFF: &str = "z80_iff";

/// An interrupt entry.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Entry {
    /// The non-maskable interrupt: a call to 0x0066.
    Nmi = 0,
    /// Mode 0 with 0xFF on the data bus: `RST 38H`.
    Im0 = 1,
    /// Mode 1: a call to 0x0038.
    Im1 = 2,
    /// Mode 2 with 0xFF on the data bus: a call through the word at
    /// `I:0xFF`.
    Im2 = 3,
}

impl Entry {
    /// The entry of a maskable interrupt in mode `im` (0 to 2).
    pub fn maskable(im: u8) -> Option<Entry> {
        Some(match im {
            0 => Entry::Im0,
            1 => Entry::Im1,
            2 => Entry::Im2,
            _ => return None,
        })
    }

    /// The address of its block.
    pub fn addr(self) -> u64 {
        ENTRY + self as u64
    }
}

/// Where a block's sync point goes, besides control transfers, `HALT` and
/// the instructions that set IFF1.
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
    /// Whether operand bytes (immediates, displacements, addresses) are
    /// read from memory in their machine cycles when the instruction runs,
    /// rather than taken from the bytes lifted: for code in RAM whose
    /// operands change. Opcode and prefix bytes are always the lifted ones,
    /// and transfers to an operand address are computed.
    pub live_operands: bool,
    /// Wait T-states the machine adds to every M1 cycle (0 on most
    /// machines, 1 on the MSX). Each instruction is charged `m1_extra` per
    /// M1 cycle: one for an unprefixed opcode, two for a CB, ED, DD or FD
    /// prefixed one (DD CB and FD CB included, whose last two bytes are
    /// plain reads), one for an interrupt acknowledge; a repeating block
    /// instruction pays again on each repeat, which fetches it anew. Every
    /// bus access moves later by the waits of the M1 cycles before it.
    pub m1_extra: u8,
    /// The CPU: its templates are the base model's except those its
    /// overlay changes.
    pub variant: Variant,
}

impl Options {
    /// The default policy over `map`.
    pub fn new(map: IoMap) -> Options {
        Options {
            map,
            sync: SyncPolicy::default(),
            live_operands: false,
            m1_extra: 0,
            variant: Variant::Z80,
        }
    }
}

/// Why an instruction was not lifted.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LiftError {
    /// The bytes end inside an instruction.
    Decode(DecodeError),
    /// A combination the templates cannot express.
    Unsupported(&'static str),
    /// A synthetic address that names no block.
    Address(u64),
}

impl fmt::Display for LiftError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            LiftError::Decode(e) => e.fmt(f),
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

/// The fixed and live templates of `variant` that replace the base model's
/// for `code` of `group` (`None` when the base model's are its own).
fn variant_template(
    variant: Variant,
    group: Group,
    code: u8,
) -> Option<(&'static tab::Tab, Option<&'static tab::Tab>)> {
    let (g, c) = (group as u8, code);
    match variant {
        Variant::Z80 | Variant::Ez80 => None,
        Variant::R800 => {
            generated_r800::template(g, c).map(|t| (t, generated_r800::template_live(g, c)))
        }
    }
}

/// Whether `variant` has its own template for `code` of `group`, one that
/// differs from the base model's.
pub fn has_variant_template(variant: Variant, group: Group, code: u8) -> bool {
    variant_template(variant, group, code).is_some()
}

/// The register file of `variant`: the base model's slots, then those its
/// overlay adds.
pub fn regs_of(variant: Variant) -> RegFile {
    fn extended(
        cell: &'static OnceLock<&'static [RegDecl]>,
        extra: &[RegDecl],
    ) -> &'static [RegDecl] {
        cell.get_or_init(|| {
            let mut all = regs::DECLS.to_vec();
            all.extend_from_slice(extra);
            Box::leak(all.into_boxed_slice())
        })
    }
    static R800: OnceLock<&'static [RegDecl]> = OnceLock::new();
    let (cell, extra): (&'static OnceLock<&'static [RegDecl]>, &[RegDecl]) = match variant {
        Variant::Z80 | Variant::Ez80 => return regs::regs(),
        Variant::R800 => (&R800, &generated_r800::EXTRA),
    };
    if extra.is_empty() {
        return regs::regs();
    }
    RegFile::new(variant.name(), extended(cell, extra))
}

/// One lifted block with what the template recorded.
pub struct Lifted {
    /// The block.
    pub block: Block,
    /// The instruction length in bytes (0 for an entry).
    pub len: u16,
    /// The instruction bytes fetched: offset from the instruction's address
    /// and the T-state of their machine cycle.
    pub fetches: Vec<(u16, u32)>,
}

/// How one template runs: its live operand form, the machine's M1 wait and
/// the CPU variant.
#[derive(Clone, Copy)]
struct Mode {
    live: bool,
    m1_extra: u8,
    variant: Variant,
}

/// Runs the template of `code` in `group` for the instruction `bytes` at
/// `pc`; `taken` lifts the taken continuation of a conditional `CALL` or
/// `RET`.
fn run(
    group: Group,
    code: u8,
    bytes: [u8; 4],
    pc: u16,
    taken: bool,
    mode: Mode,
) -> Result<Lifted, LiftError> {
    let Mode {
        live,
        m1_extra,
        variant,
    } = mode;
    let template = match variant_template(variant, group, code) {
        Some((fixed, live_form)) => live.then_some(live_form).flatten().unwrap_or(fixed),
        None => live
            .then(|| generated::template_live(group as u8, code))
            .flatten()
            .or_else(|| generated::template(group as u8, code))
            .ok_or(LiftError::Unsupported("an opcode without a template"))?,
    };
    let opcodes = match group {
        Group::Base | Group::Accept | Group::Lone => 0b1,
        Group::Cb | Group::Ed | Group::Dd | Group::Fd => 0b11,
        Group::Ddcb | Group::Fdcb => 0b1011,
    };
    debug_assert!(group == Group::Accept || crate::decode::opcode_mask(&bytes) == Ok(opcodes));
    let mut b = Builder::new(regs_of(variant), Width::W16, u64::from(pc));
    let elapsed = if taken {
        let mut probe = Builder::new(regs_of(variant), Width::W16, u64::from(pc));
        let mut st = St::new(bytes, pc, false, 0);
        st.set_opcodes(opcodes);
        st.set_m1_extra(u32::from(m1_extra), group == Group::Accept);
        tab::run(template, &mut probe, &mut st);
        st.finish(&mut probe)
            .map_err(LiftError::Unsupported)?
            .elapsed
    } else {
        0
    };
    let mut st = St::new(bytes, pc, taken, elapsed);
    st.set_opcodes(opcodes);
    st.set_m1_extra(u32::from(m1_extra), group == Group::Accept);
    tab::run(template, &mut b, &mut st);
    let fetches = st.fetches.clone();
    let fin = st.finish(&mut b).map_err(LiftError::Unsupported)?;
    let len = if taken || group == Group::Accept {
        0
    } else {
        fin.len
    };
    let mut block = b.finish(
        u32::from(len),
        Exit {
            next: fin.next,
            flow: if group == Group::Accept {
                Flow::Jump
            } else {
                fin.flow
            },
        },
    );
    if taken {
        block.pc = HALF | u64::from(pc);
    }
    Ok(Lifted {
        block,
        len,
        fetches,
    })
}

/// Places the sync point of `block` and classifies its accesses.
fn finish(mut l: Lifted, opts: &Options, half: bool, control: bool) -> Lifted {
    let mut block = relift_ir::dce(&classify_io(&l.block, &opts.map));
    let iff1 = block.insts.iter().rev().find_map(|i| match i.op {
        Op::Set(r, v) if r == regs::IFF1 => Some(v),
        _ => None,
    });
    let sets_iff1 = iff1.is_some();
    let stores = || {
        block.insts.iter().any(|i| match &i.op {
            Op::IoStore { .. } => true,
            Op::Intrinsic(c) => c.name == PORT_OUT,
            _ => false,
        })
    };
    let sync = !half
        && (control
            || sets_iff1
            || match opts.sync {
                SyncPolicy::Blocks => false,
                SyncPolicy::IoStores => stores(),
                SyncPolicy::Every => true,
            });
    if let Some(v) = iff1 {
        block.insts.push(relift_ir::Inst {
            op: Op::intrinsic(IFF, vec![v]),
            width: None,
        });
    }
    if sync {
        block.insts.push(relift_ir::Inst {
            op: Op::Sync,
            width: None,
        });
    }
    l.block = block;
    l
}

/// Lifts the block at `pc` as the frontend does: a plain address is the
/// instruction there; the instruction's address plus [`HALF`] is the taken
/// continuation of a conditional `CALL` or `RET`; [`ENTRY`] plus an
/// [`Entry`] is an interrupt entry. `bytes` start at the instruction (any
/// for an entry); four are enough for any instruction.
///
/// # Errors
///
/// The bytes end inside an instruction, or the address names no block.
pub fn lift_bytes(bytes: &[u8], pc: u64, opts: &Options) -> Result<Lifted, LiftError> {
    if pc & !0xFFFF == ENTRY {
        let code = u8::try_from(pc & 0xFFFF)
            .ok()
            .filter(|c| *c < 4)
            .ok_or(LiftError::Address(pc))?;
        let mode = Mode {
            live: false,
            m1_extra: opts.m1_extra,
            variant: opts.variant,
        };
        let l = run(Group::Accept, code, [0; 4], 0, false, mode)?;
        let mut l = finish(l, opts, false, true);
        l.block.pc = pc;
        return Ok(l);
    }
    let taken = match pc & !0xFFFF {
        0 => false,
        HALF => true,
        _ => return Err(LiftError::Address(pc)),
    };
    let real = (pc & 0xFFFF) as u16;
    let (group, code) = decode(bytes)?;
    let mut window = [0u8; 4];
    for (w, b) in window.iter_mut().zip(bytes) {
        *w = *b;
    }
    let mode = Mode {
        live: opts.live_operands,
        m1_extra: opts.m1_extra,
        variant: opts.variant,
    };
    let plain = run(group, code, window, real, false, mode)?;
    let is_half = matches!(plain.block.exit.next, relift_ir::Next::Select { taken, .. } if taken == HALF | u64::from(real));
    if taken && !is_half {
        return Err(LiftError::Address(pc));
    }
    let l = if taken {
        run(group, code, window, real, true, mode)?
    } else {
        plain
    };
    let after = u64::from(real.wrapping_add(l.len));
    let control = l
        .block
        .insts
        .iter()
        .any(|i| matches!(&i.op, Op::Intrinsic(c) if c.name == HALT))
        || !matches!(l.block.exit.flow, relift_ir::Flow::Jump)
        || !matches!(l.block.exit.next, relift_ir::Next::Const(n) if n == after);
    Ok(finish(l, opts, is_half && !taken, control))
}
