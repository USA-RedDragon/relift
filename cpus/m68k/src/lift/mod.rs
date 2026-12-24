//! The lifting templates generated from the Sail model, the template
//! state `St` they run against, and the guest lifter over them
//! ([`lift_bytes`]).
//!
//! A template lifts one instruction at the block's address (`b.pc()`)
//! into IR. An exception the instruction may raise at run time is an
//! exception site: the first lift leaves the block through a guard with
//! code [`rt::SITE`] plus the site number when the site's condition holds,
//! and a second lift with [`St::take`](rt::St) set to that site takes the
//! exception there, through the shared exception template of its vector
//! ([`EXC_FORMS`]). A fault while that template stacks the frame is a site
//! of its own ([`rt::XSITE`]).
//!
//! The guest lifter names each lift by a block address:
//!
//! * an instruction at its 24-bit address;
//! * the lift that takes site `k` of the instruction at `pc` at
//!   [`site_addr`]`(pc, k)`, and the lift of that one that takes site `x`
//!   of its exception template at [`xsite_addr`];
//! * an entry block, which the runtime runs for an interrupt or an
//!   exception it raises, at [`ENTRY`] plus the vector (reset at
//!   [`ENTRY`], autovector `n` at [`ENTRY`] + 24 + `n`). It stacks the
//!   return address in [`regs::RET`](crate::regs::RET), which the runtime
//!   stores first, sets the mask to [`regs::LEVEL`](crate::regs::LEVEL)
//!   and reads the vector through the bus.
//!
//! Every data access, the vector reads included, is an `IoLoad` or
//! `IoStore` of kind `Any` placed at its clock: the block ticks the
//! clocks before the access's bus cycle starts, and the rest at the end.
//! Instruction words are the bytes lifted. `STOP`, `RESET` and `TAS` to
//! memory call the intrinsics [`STOP`], [`RESET`] and [`TAS`].

mod generated;
pub mod rt;
mod tab;

pub use generated::{EXC_FORMS, Encoding, FORMS};

use std::collections::HashMap;

use relift_ir::{Block, Builder, Exit, Flow, IoMap, Next, Op, Value, Width, classify_io};

use crate::regs;
use rt::{Access, Bus, St};

/// The address of the entry blocks: this plus the vector number.
pub const ENTRY: u64 = 0x100_0000;

/// The intrinsic `STOP` calls once its clocks are charged: `(mask)`, the
/// interrupt mask the instruction set. The CPU layer waits until an
/// interrupt above the mask is pending; the block goes on to the next
/// instruction and its sync point takes the interrupt.
pub const STOP: &str = "m68k_stop";

/// The intrinsic of `RESET`'s reset line: `()`, the machine resets its
/// devices.
pub const RESET: &str = "m68k_reset";

/// The intrinsic of `TAS`'s locked read-modify-write cycle on memory:
/// `(address) -> byte`, the byte read; the machine writes it back with bit
/// 7 set unless its bus refuses the write.
pub const TAS: &str = "m68k_tas";

/// The block that takes exception site `k` of the instruction at `pc`.
#[must_use]
pub const fn site_addr(pc: u64, k: u32) -> u64 {
    (pc & 0xFF_FFFF) | ((k as u64 + 2) << 24)
}

/// The block that takes site `x` of the exception template entered from
/// block `at` (a [`site_addr`] or an entry block).
#[must_use]
pub const fn xsite_addr(at: u64, x: u32) -> u64 {
    (at & 0xFFFF_FFFF) | ((x as u64 + 1) << 32)
}

/// The entry block of vector `v`.
#[must_use]
pub const fn entry(v: u8) -> u64 {
    ENTRY + v as u64
}

/// The entry block of autovector interrupt level `n` (1 to 7).
#[must_use]
pub const fn autovector(n: u8) -> u64 {
    ENTRY + 24 + n as u64
}

/// The member of the 68000 family the templates are for. Only the 68000's
/// are generated; another needs its overlay after `m68000.sail`
/// (`cpus/m68k/gen/README.md`).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub enum Variant {
    /// The MC68000.
    #[default]
    M68000,
    /// The MC68EC000.
    M68EC000,
    /// The Philips SCC68070.
    M68070,
}

impl Variant {
    /// The overlay its templates need, after `m68000.sail`.
    #[must_use]
    pub fn overlay(self) -> Option<&'static str> {
        match self {
            Variant::M68000 => None,
            Variant::M68EC000 => Some("cpus/m68k/sail/m68ec000.sail"),
            Variant::M68070 => Some("cpus/m68k/sail/m68070.sail"),
        }
    }
}

/// Where a block's sync point goes besides control transfers, `STOP`,
/// `RESET` and the instructions that write the interrupt mask.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum SyncPolicy {
    /// Nowhere else: interrupts are taken at the end of each basic block.
    Blocks,
    /// Also after each instruction that stores to something that may be a
    /// device.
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
    /// The CPU.
    pub variant: Variant,
}

impl Options {
    /// The default policy over `map` for the 68000.
    #[must_use]
    pub fn new(map: IoMap) -> Options {
        Options {
            map,
            sync: SyncPolicy::default(),
            variant: Variant::M68000,
        }
    }
}

/// One lifted block with what the template recorded.
pub struct Lifted {
    /// The block.
    pub block: Block,
    /// The instruction length in bytes (0 for an entry block).
    pub len: u16,
    /// The bus accesses in order, with their clocks.
    pub accesses: Vec<Access>,
    /// The vector of the exception the block takes, if any.
    pub vector: Option<u32>,
}

/// Why a template refused to lift.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LiftError {
    /// An undefined encoding.
    Undefined(Encoding),
    /// An encoding whose behaviour the model leaves unpredictable.
    Unpredictable(Encoding),
    /// An instruction the templates do not lift.
    Unsupported(Encoding),
    /// An address that names no block.
    Address(u64),
    /// The bytes end inside the instruction.
    Truncated(u64),
    /// A CPU whose templates are not generated.
    Variant(Variant),
}

impl core::fmt::Display for LiftError {
    fn fmt(&self, f: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
        match self {
            LiftError::Undefined(e) => write!(f, "undefined encoding (template {:#06x})", e.0),
            LiftError::Unpredictable(e) => {
                write!(f, "unpredictable encoding (template {:#06x})", e.0)
            }
            LiftError::Unsupported(e) => write!(f, "unsupported (template {:#06x})", e.0),
            LiftError::Address(a) => write!(f, "{a:#x} names no block"),
            LiftError::Truncated(a) => write!(f, "the bytes end inside the instruction at {a:#x}"),
            LiftError::Variant(v) => write!(
                f,
                "{v:?} is not generated: it needs the overlay {}",
                v.overlay().unwrap_or("cpus/m68k/sail/m68000.sail")
            ),
        }
    }
}

impl std::error::Error for LiftError {}

/// A template: the operation word (or vector number), the builder and the
/// template state.
pub type GenFn = fn(u32, &mut Builder, &mut rt::St) -> Result<(), LiftError>;

/// The template of operation word `word`.
#[must_use]
pub fn template(word: u16) -> GenFn {
    crate::decode(word).template()
}

/// The shared exception template of vector `vector`.
#[must_use]
pub fn exc_template(vector: u8) -> Option<GenFn> {
    exc_form(u16::from(vector))
}

/// The template of the entry block of vector `vector`, whose word is 0x100
/// plus the vector.
#[must_use]
pub fn entry_template(vector: u8) -> Option<GenFn> {
    exc_form(0x100 | u16::from(vector))
}

fn exc_form(word: u16) -> Option<GenFn> {
    EXC_FORMS
        .iter()
        .find(|(m, v, _)| word & m == *v)
        .map(|x| x.2)
}

/// The instruction-stream words of `bytes` at `pc`, big endian.
fn words(bytes: &[u8], pc: u32) -> HashMap<u32, u16> {
    bytes
        .chunks_exact(2)
        .enumerate()
        .map(|(i, w)| {
            (
                pc.wrapping_add(2 * i as u32) & 0xFF_FFFF,
                u16::from_be_bytes([w[0], w[1]]),
            )
        })
        .collect()
}

/// The constant a value is, if it is one.
fn konst(b: &Block, v: Value) -> Option<u64> {
    match &b.insts.get(v.index())?.op {
        Op::Const(k) => Some(k.get() as u64),
        _ => None,
    }
}

/// The exit of a block whose next PC is `next` (none: the template ended
/// in a fault that stays on the instruction), with the next PC on the
/// 24-bit bus.
fn exit(b: &mut Builder, next: Option<Value>, flow: Flow, pc: u64) -> Exit {
    let next = match next {
        None => Next::Const(pc & 0xFF_FFFF),
        Some(v) => {
            let m = b.konst(Width::W32, 0xFF_FFFF);
            Next::Dynamic(b.and(v, m))
        }
    };
    Exit { next, flow }
}

/// Turns a computed exit that simplification left constant, or a select of
/// two constants, into a known one.
fn known_exit(mut block: Block) -> Block {
    if let Next::Dynamic(v) = block.exit.next {
        if let Some(a) = konst(&block, v) {
            block.exit.next = Next::Const(a);
        } else if let Some(Op::Select(c, t, f)) = block.insts.get(v.index()).map(|i| i.op.clone())
            && let (Some(t), Some(f)) = (konst(&block, t), konst(&block, f))
        {
            block.exit.next = Next::Select {
                cond: c,
                taken: t,
                not_taken: f,
            };
        }
    }
    block
}

/// Runs one template in the bus form: the probe pass for the guards of
/// its exception sites when it has any, then the pass with the effects.
fn run(
    f: GenFn,
    word: u32,
    at: u64,
    pc: u32,
    code: HashMap<u32, u16>,
    take: Option<u32>,
    xtake: Option<u32>,
) -> Result<(Builder, St), LiftError> {
    let mut b = Builder::new(regs::file(), Width::W32, at);
    let mut probe = St::new(pc, code.clone(), take);
    probe.mode = Bus::Io;
    probe.probe = true;
    probe.xtake = xtake;
    f(word, &mut b, &mut probe)?;
    let mut st = St::new(pc, code, take);
    st.mode = Bus::Io;
    st.xtake = xtake;
    f(word, &mut b, &mut st)?;
    st.finish(&mut b);
    Ok((b, st))
}

/// Whether the instruction's block writes the interrupt mask.
fn writes_mask(block: &Block) -> bool {
    block
        .insts
        .iter()
        .any(|i| matches!(i.op, Op::Set(r, _) if r == regs::IPL))
}

/// Places the sync point of `block` and classifies its accesses.
fn finish(block: Block, opts: &Options, control: bool) -> Block {
    let mut block =
        relift_ir::opt::dce_unused_loads(&relift_ir::simplify(&classify_io(&block, &opts.map)));
    block = known_exit(block);
    let calls = block
        .insts
        .iter()
        .any(|i| matches!(&i.op, Op::Intrinsic(c) if c.name == STOP || c.name == RESET));
    let stores = block
        .insts
        .iter()
        .any(|i| matches!(i.op, Op::IoStore { .. }));
    let sync = control
        || calls
        || writes_mask(&block)
        || !matches!(block.exit.flow, Flow::Jump)
        || match opts.sync {
            SyncPolicy::Blocks => false,
            SyncPolicy::IoStores => stores,
            SyncPolicy::Every => true,
        };
    if sync {
        block.insts.push(relift_ir::Inst {
            op: Op::Sync,
            width: None,
        });
    }
    block
}

/// Lifts the block at `pc` (see the module docs for the addresses):
/// `bytes` start at the instruction (any for an entry block); ten are
/// enough for any 68000 instruction.
///
/// # Errors
///
/// The address names no block, the bytes end inside the instruction, or
/// the variant's templates are not generated.
pub fn lift_bytes(bytes: &[u8], pc: u64, opts: &Options) -> Result<Lifted, LiftError> {
    if opts.variant != Variant::M68000 {
        return Err(LiftError::Variant(opts.variant));
    }
    if pc >> 40 != 0 {
        return Err(LiftError::Address(pc));
    }
    let xtake = match (pc >> 32) as u32 {
        0 => None,
        x => Some(x - 1),
    };
    let hi = (pc >> 24) as u32 & 0xFF;
    let low = (pc & 0xFF_FFFF) as u32;
    if hi == 1 {
        let v = u8::try_from(low).map_err(|_| LiftError::Address(pc))?;
        let f = entry_template(v).ok_or(LiftError::Address(pc))?;
        let (mut b, st) = run(f, 0x100 | u32::from(v), pc, 0, HashMap::new(), None, xtake)?;
        let e = exit(&mut b, st.next, Flow::Jump, pc);
        let block = b.finish(0, e);
        let block = finish(block, opts, true);
        return Ok(Lifted {
            block,
            len: 0,
            accesses: st.bus,
            vector: Some(u32::from(v)),
        });
    }
    let take = match hi {
        0 if xtake.is_none() => None,
        0 => return Err(LiftError::Address(pc)),
        k => Some(k - 2),
    };
    if low & 1 != 0 {
        return Err(LiftError::Address(pc));
    }
    if bytes.len() < 2 {
        return Err(LiftError::Truncated(pc));
    }
    let word = u16::from_be_bytes([bytes[0], bytes[1]]);
    let g = crate::decode(word);
    if take.is_some_and(|k| k >= g.sites()) {
        return Err(LiftError::Address(pc));
    }
    let code = words(bytes, low);
    let (mut b, st) = run(g.template(), u32::from(word), pc, low, code, take, xtake)?;
    let len = 2 + st.ext_bytes();
    if usize::from(len) > bytes.len() & !1 {
        return Err(LiftError::Truncated(pc));
    }
    let after = u64::from(low.wrapping_add(u32::from(len)) & 0xFF_FFFF);
    let flow = if st.took_vec.is_some() {
        Flow::Jump
    } else {
        match g.ast() {
            "JSR" | "BSR" => Flow::Call { ret: after },
            "RTS" | "RTR" | "RTE" => Flow::Return,
            _ => Flow::Jump,
        }
    };
    let e = exit(&mut b, st.next, flow, pc);
    let block = b.finish(u32::from(len), e);
    let control = st.took_vec.is_some() || !matches!(flow, Flow::Jump);
    let mut block = finish(block, opts, control);
    if !matches!(block.exit.next, Next::Const(n) if n == after)
        && !block.insts.iter().any(|i| matches!(i.op, Op::Sync))
    {
        block.insts.push(relift_ir::Inst {
            op: Op::Sync,
            width: None,
        });
    }
    Ok(Lifted {
        block,
        len,
        accesses: st.bus,
        vector: st.took_vec,
    })
}
