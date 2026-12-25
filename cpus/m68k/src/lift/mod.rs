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
//! * an instruction at its 24-bit address (its 20-bit address on the
//!   MC68008, with the 68000's names; its 32-bit address on the
//!   SCC68070, whose names are the ones below with the fields 8 bits
//!   higher: [`Variant::site_addr`], [`Variant::xsite_addr`],
//!   [`Variant::entry`]);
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
//! An exception taken without a site (`TRAP`, an illegal word) ends its
//! block in a call to the handler that returns to the PC it stacks; a site
//! block ends in a jump to the handler, which the runtime runs as a nested
//! call (`rl_m68k_take`) and goes on where its `RTE` returns.
//!
//! Every data access, the vector reads included, is an `IoLoad` or
//! `IoStore` of kind `Any` placed at its clock: the block ticks the
//! clocks before the access's bus cycle starts, and the rest at the end.
//! Instruction words are the bytes lifted. `STOP`, `RESET` and `TAS` to
//! memory call the intrinsics [`STOP`], [`RESET`] and [`TAS`].

mod generated;
mod generated008;
mod generated070;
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

/// The member of the 68000 family the templates are for. The 68000's,
/// the SCC68070's and the MC68008's are generated; another needs its
/// overlay after
/// `m68000.sail` (`cpus/m68k/gen/README.md`).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub enum Variant {
    /// The MC68000.
    #[default]
    M68000,
    /// The MC68EC000.
    M68EC000,
    /// The Philips SCC68070: the 68000 instruction set on a 32-bit
    /// address that is never cut to 24 bits, 68010-style frames with a
    /// format word (`sail/m68070.sail`) and its own clocks.
    M68070,
    /// The Motorola MC68008 (48-pin): the 68000 on an 8-bit data bus, so
    /// every word access is two 4-clock byte cycles, and a 20-bit address
    /// that wraps at 1 MB (`sail/m68008.sail`).
    M68008,
}

/// A form: mask, value, the model's constructor, exception sites and the
/// template.
type Form = (u16, u16, &'static str, u32, GenFn);

impl Variant {
    /// The overlay its templates need, after `m68000.sail`.
    #[must_use]
    pub fn overlay(self) -> Option<&'static str> {
        match self {
            Variant::M68000 => None,
            Variant::M68EC000 => Some("cpus/m68k/sail/m68ec000.sail"),
            Variant::M68070 => Some("cpus/m68k/sail/m68070.sail"),
            Variant::M68008 => Some("cpus/m68k/sail/m68008.sail"),
        }
    }

    /// Whether its templates are generated.
    #[must_use]
    pub fn generated(self) -> bool {
        self != Variant::M68EC000
    }

    /// The bit where the kind of a block name starts: 24 on the 68000
    /// and the MC68008, 32 on the SCC68070, whose instructions are at
    /// 32-bit addresses.
    #[must_use]
    pub const fn shift(self) -> u32 {
        match self {
            Variant::M68070 => 32,
            _ => 24,
        }
    }

    /// The instruction address bits: 24 on the 68000, 20 on the MC68008
    /// (the 48-pin package's A0-A19), 32 on the SCC68070.
    #[must_use]
    pub const fn addr_mask(self) -> u64 {
        match self {
            Variant::M68008 => 0xF_FFFF,
            _ => (1 << self.shift()) - 1,
        }
    }

    /// The entry block of vector `v`.
    #[must_use]
    pub const fn entry(self, v: u8) -> u64 {
        (1 << self.shift()) + v as u64
    }

    /// The entry block of autovector interrupt level `n` (1 to 7).
    #[must_use]
    pub const fn autovector(self, n: u8) -> u64 {
        self.entry(24 + n)
    }

    /// The block that takes exception site `k` of the instruction at `pc`.
    #[must_use]
    pub const fn site_addr(self, pc: u64, k: u32) -> u64 {
        (pc & self.addr_mask()) | ((k as u64 + 2) << self.shift())
    }

    /// The block that takes site `x` of the exception template entered
    /// from block `at`.
    #[must_use]
    pub const fn xsite_addr(self, at: u64, x: u32) -> u64 {
        let s = self.shift() + 8;
        (at & ((1 << s) - 1)) | ((x as u64 + 1) << s)
    }

    /// Where a block goes when it leaves the CPU halted ([`HALT`] on the
    /// 68000).
    #[must_use]
    pub const fn halt(self) -> u64 {
        self.entry(0) + 0x100
    }

    fn forms(self) -> (&'static [Form], &'static [(u16, u16, GenFn)]) {
        match self {
            Variant::M68070 => (generated070::FORMS, generated070::EXC_FORMS),
            Variant::M68008 => (generated008::FORMS, generated008::EXC_FORMS),
            _ => (FORMS, EXC_FORMS),
        }
    }

    /// The form of operation word `word` in its generated templates: the
    /// mask of fixed bits, their value and the model's constructor.
    #[must_use]
    pub fn form_of(self, word: u16) -> (u16, u16, &'static str) {
        let f = self.form(word);
        (f.0, f.1, f.2)
    }

    fn form(self, word: u16) -> &'static Form {
        match self {
            Variant::M68070 => {
                static TABLE: std::sync::OnceLock<Vec<u16>> = std::sync::OnceLock::new();
                let t = TABLE.get_or_init(|| crate::decode::table_of(generated070::FORMS));
                &generated070::FORMS[usize::from(t[usize::from(word)])]
            }
            Variant::M68008 => {
                static TABLE: std::sync::OnceLock<Vec<u16>> = std::sync::OnceLock::new();
                let t = TABLE.get_or_init(|| crate::decode::table_of(generated008::FORMS));
                &generated008::FORMS[usize::from(t[usize::from(word)])]
            }
            _ => &FORMS[usize::from(crate::decode(word).0)],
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
    exc_form_of(Variant::M68000, word)
}

fn exc_form_of(v: Variant, word: u16) -> Option<GenFn> {
    v.forms()
        .1
        .iter()
        .find(|(m, v, _)| word & m == *v)
        .map(|x| x.2)
}

/// The instruction-stream words of `bytes` at `pc`, big endian, on an
/// address of `mask`.
fn words(bytes: &[u8], pc: u32, mask: u32) -> HashMap<u32, u16> {
    bytes
        .as_chunks::<2>()
        .0
        .iter()
        .enumerate()
        .map(|(i, w)| (pc.wrapping_add(2 * i as u32) & mask, u16::from_be_bytes(*w)))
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
/// variant's address (`mask`: 24 bits on the 68000, 20 on the MC68008,
/// 32 on the SCC68070).
fn exit(b: &mut Builder, next: Option<Value>, flow: Flow, pc: u64, mask: u64) -> Exit {
    let next = match next {
        None => Next::Const(pc & mask),
        Some(v) if mask == 0xFFFF_FFFF => Next::Dynamic(v),
        Some(v) => {
            let m = b.konst(Width::W32, mask as u128);
            Next::Dynamic(b.and(v, m))
        }
    };
    Exit { next, flow }
}

/// Turns a computed exit that simplification left constant, or a select of
/// two constants, into a known one.
fn known_exit(mut block: Block) -> Block {
    if let Next::Dynamic(mut v) = block.exit.next {
        let mut mask = u64::MAX;
        if let Some(Op::Bin(relift_ir::BinOp::And, x, m)) =
            block.insts.get(v.index()).map(|i| i.op.clone())
            && let Some(k) = konst(&block, m)
        {
            v = x;
            mask = k;
        }
        if let Some(a) = konst(&block, v) {
            block.exit.next = Next::Const(a & mask);
        } else if let Some(Op::Select(c, t, f)) = block.insts.get(v.index()).map(|i| i.op.clone())
            && let (Some(t), Some(f)) = (konst(&block, t), konst(&block, f))
        {
            block.exit.next = Next::Select {
                cond: c,
                taken: t & mask,
                not_taken: f & mask,
            };
        }
    }
    block
}

/// Runs one template in the bus form: the probe pass for the guards of
/// its exception sites when it has any, then the pass with the effects.
/// The builder's address is the instruction's, which the templates read;
/// the caller gives the block its own address after.
fn run(
    f: GenFn,
    word: u32,
    pc: u32,
    code: HashMap<u32, u16>,
    take: Option<u32>,
    xtake: Option<u32>,
    opts: &Options,
) -> Result<(Builder, St), LiftError> {
    let var = opts.variant;
    let map = (var == Variant::M68008).then(|| opts.map.clone());
    let mask = var.addr_mask() as u32;
    let mut b = Builder::new(regs::file(), Width::W32, u64::from(pc));
    let mut probe = St::new(pc, code.clone(), take);
    probe.mode = Bus::Io;
    probe.probe = true;
    probe.xtake = xtake;
    probe.code_mask = mask;
    probe.variant = var;
    probe.map.clone_from(&map);
    f(word, &mut b, &mut probe)?;
    let mut st = St::new(pc, code, take);
    st.mode = Bus::Io;
    st.xtake = xtake;
    st.code_mask = mask;
    st.variant = var;
    st.map = map;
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

/// The address a block goes to when it leaves the CPU halted (a fault while
/// it stacked an address or bus error frame, the double bus fault): no
/// code is there, and the runtime stops the guest with a report, as the
/// 68000 stops until a reset.
pub const HALT: u64 = ENTRY + 0x100;

/// Sends the exit of `block` to [`HALT`] when the block leaves PROC_STATE
/// halted: always when it writes the constant, else when the value it
/// writes is the halted state.
fn halt_exit(mut block: Block, halt_at: u64) -> Block {
    let Some(v) = block.insts.iter().rev().find_map(|i| match i.op {
        Op::Set(r, v) if r == regs::PSTATE => Some(v),
        _ => None,
    }) else {
        return block;
    };
    match konst(&block, v) {
        Some(2) => {
            block.exit.next = Next::Const(halt_at);
            block.exit.flow = Flow::Jump;
            return block;
        }
        Some(_) => return block,
        None => {}
    }
    let push = |b: &mut Block, op: Op, w: Width| {
        b.insts.push(relift_ir::Inst { op, width: Some(w) });
        Value(b.insts.len() as u32 - 1)
    };
    let two = push(
        &mut block,
        Op::Const(relift_ir::Konst::new(2)),
        Width::new(2),
    );
    let halted = push(&mut block, Op::Cmp(relift_ir::CmpOp::Eq, v, two), Width::W1);
    let halt = push(
        &mut block,
        Op::Const(relift_ir::Konst::new(u128::from(halt_at))),
        Width::W32,
    );
    block.exit.next = match block.exit.next {
        Next::Const(n) => Next::Select {
            cond: halted,
            taken: halt_at,
            not_taken: n,
        },
        Next::Select {
            cond,
            taken,
            not_taken,
        } => {
            let t = push(
                &mut block,
                Op::Const(relift_ir::Konst::new(u128::from(taken))),
                Width::W32,
            );
            let f = push(
                &mut block,
                Op::Const(relift_ir::Konst::new(u128::from(not_taken))),
                Width::W32,
            );
            let n = push(&mut block, Op::Select(cond, t, f), Width::W32);
            Next::Dynamic(push(&mut block, Op::Select(halted, halt, n), Width::W32))
        }
        Next::Dynamic(n) => {
            Next::Dynamic(push(&mut block, Op::Select(halted, halt, n), Width::W32))
        }
    };
    block.exit.flow = Flow::Jump;
    block
}

/// Places the sync point of `block` and classifies its accesses.
fn finish(block: Block, opts: &Options, control: bool) -> Block {
    let mut block =
        relift_ir::opt::dce_unused_loads(&relift_ir::simplify(&classify_io(&block, &opts.map)));
    block = halt_exit(known_exit(block), opts.variant.halt());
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

/// Lifts the block at `pc` (see the module docs for the addresses, and
/// [`Variant::site_addr`] for the SCC68070's): `bytes` start at the
/// instruction (any for an entry block); ten are enough for any 68000
/// instruction.
///
/// # Errors
///
/// The address names no block, the bytes end inside the instruction, or
/// the variant's templates are not generated.
pub fn lift_bytes(bytes: &[u8], pc: u64, opts: &Options) -> Result<Lifted, LiftError> {
    let var = opts.variant;
    if !var.generated() {
        return Err(LiftError::Variant(var));
    }
    let sh = var.shift();
    let amask = var.addr_mask();
    if pc >> (sh + 16) != 0 {
        return Err(LiftError::Address(pc));
    }
    let xtake = match (pc >> (sh + 8)) as u32 {
        0 => None,
        x => Some(x - 1),
    };
    let hi = (pc >> sh) as u32 & 0xFF;
    let low = (pc & amask) as u32;
    if hi == 1 {
        let v = u8::try_from(low).map_err(|_| LiftError::Address(pc))?;
        let f = exc_form_of(var, 0x100 | u16::from(v)).ok_or(LiftError::Address(pc))?;
        let (mut b, st) = run(
            f,
            0x100 | u32::from(v),
            0,
            HashMap::new(),
            None,
            xtake,
            opts,
        )?;
        let e = exit(&mut b, st.next, Flow::Jump, pc, amask);
        let mut block = b.finish(0, e);
        block.pc = pc;
        let block = finish(block, opts, true);
        return Ok(Lifted {
            block,
            len: 0,
            accesses: st.bus,
            vector: Some(u32::from(v)),
        });
    }
    let take = match hi {
        0 => None,
        k => Some(k - 2),
    };
    if low & 1 != 0 {
        return Err(LiftError::Address(pc));
    }
    if bytes.len() < 2 {
        return Err(LiftError::Truncated(pc));
    }
    let word = u16::from_be_bytes([bytes[0], bytes[1]]);
    let &(_, _, ast, sites, template) = var.form(word);
    if take.is_some_and(|k| k >= sites) {
        return Err(LiftError::Address(pc));
    }
    let code = words(bytes, low, amask as u32);
    let (mut b, st) = run(template, u32::from(word), low, code, take, xtake, opts)?;
    let len = 2 + st.ext_bytes();
    if usize::from(len) > bytes.len() & !1 {
        return Err(LiftError::Truncated(pc));
    }
    let after = u64::from(low.wrapping_add(u32::from(len))) & amask;
    let flow = if let Some(v) = st.took_vec {
        if take.is_some() || xtake.is_some() {
            Flow::Jump
        } else {
            Flow::Call {
                ret: if (32..48).contains(&v) {
                    after
                } else {
                    u64::from(low)
                },
            }
        }
    } else {
        match ast {
            "JSR" | "BSR" => Flow::Call { ret: after },
            "RTS" | "RTR" | "RTE" => Flow::Return,
            _ => Flow::Jump,
        }
    };
    let e = exit(&mut b, st.next, flow, pc, amask);
    let mut block = b.finish(u32::from(len), e);
    block.pc = pc;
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
