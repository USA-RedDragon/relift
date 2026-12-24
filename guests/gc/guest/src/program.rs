//! A DOL lifted into one C unit for the runtime's GameCube program
//! (`runtime/guests/gc/run`): the DOL's sections as a module, discovery from
//! its entry with the Gekko frontend, the code its start-up writes to the
//! exception vectors (found by the boot trace, [`crate::trace`]) as a second
//! module lifted at its destination, and the C emitter with the GameCube
//! address map.

use std::collections::{BTreeMap, BTreeSet};

pub(crate) mod rel;
pub use rel::{lift_rel, lift_rel_among};

use relift_analyze::Insn;
use relift_emit::{Options, Output};
use relift_gc_formats::dol::{self, Dol};
use relift_guest::{Frontend, Module, Root, RootKind, Section, SectionKind};

use crate::frontend::{Gekko, io_map};

/// The C symbol of the unit table the emitter writes.
pub const UNIT_SYMBOL: &str = "rl_gc_unit";

/// A lifted DOL.
pub struct Lifted {
    /// The emitter's files: the prelude, the shards and the unit table,
    /// plus `traced.c`, the traced regions for `rl_gc_program`
    /// (`rl_gc_traced`, `rl_gc_traced_count`).
    pub output: Output,
    /// The code the boot trace found, by physical address, lifted at its
    /// destination.
    pub traced: BTreeMap<u32, Vec<u8>>,
    /// Runs of text no function covers whose first word lifts
    /// ([`uncovered`]): reported, never lifted.
    pub uncovered: Vec<(u64, u64)>,
    /// Why the boot trace failed, when it did: then nothing written at run
    /// time is lifted ahead, and such code stops as missed code (or is
    /// captured by a dev run, `docs/abi.md` section 6.1).
    pub trace_failure: Option<String>,
    /// The functions discovery found.
    pub functions: usize,
    /// The instructions that did not lift (each runs `rl_undefined`), by
    /// address, with the lifter's reason.
    pub failures: Vec<(u64, String)>,
}

/// The DOL in `file` as a module: its sections at their addresses, the
/// gaps between them zero, and its entry as the one root.
///
/// # Errors
///
/// The file is not a DOL.
pub fn module(file: &[u8]) -> Result<Module, dol::Error> {
    let d = Dol::parse(file)?;
    let base = d.sections.iter().map(|s| s.addr).min().unwrap_or(d.entry);
    let end = d
        .sections
        .iter()
        .map(|s| s.addr + s.size)
        .max()
        .unwrap_or(base);
    let mut image = vec![0u8; (end - base) as usize];
    let mut sections = Vec::new();
    for s in &d.sections {
        let at = (s.addr - base) as usize;
        image[at..at + s.size as usize].copy_from_slice(d.bytes(file, s));
        sections.push(Section {
            addr: u64::from(s.addr),
            size: u64::from(s.size),
            kind: if s.text {
                SectionKind::Code
            } else {
                SectionKind::Data
            },
        });
    }
    let roots = vec![Root {
        addr: u64::from(d.entry),
        kind: RootKind::Entry,
        name: None,
    }];
    let mut module = Module {
        name: "dol".into(),
        base: u64::from(base),
        image,
        sections,
        roots,
        pads: Vec::new(),
        entry_regs: Default::default(),
    };
    module.sections = split_inline_tables(&module, u64::from(d.entry));
    let pointers = data_pointers(&module);
    module.roots.extend(pointers);
    Ok(module)
}

/// The traced code as a module: each run of bytes a section at its
/// physical address, the gaps zero, and every exception vector whose first
/// word was written a root.
pub fn traced_module(code: &BTreeMap<u32, Vec<u8>>) -> Option<Module> {
    let base = *code.keys().next()?;
    let (&last, bytes) = code.iter().next_back()?;
    let end = last + bytes.len() as u32;
    let mut image = vec![0u8; (end - base) as usize];
    let mut sections = Vec::new();
    let mut roots = Vec::new();
    for (&a, b) in code {
        image[(a - base) as usize..][..b.len()].copy_from_slice(b);
        sections.push(Section {
            addr: u64::from(a),
            size: b.len() as u64,
            kind: SectionKind::Code,
        });
        let first = a.next_multiple_of(0x100);
        for v in (first..a + b.len() as u32).step_by(0x100) {
            if (0x100..0x1800).contains(&v) && v + 4 <= a + b.len() as u32 {
                roots.push(Root {
                    addr: u64::from(v),
                    kind: RootKind::Entry,
                    name: Some(format!("vector_{v:04x}")),
                });
            }
        }
    }
    Some(Module {
        name: "vectors".into(),
        base: u64::from(base),
        image,
        sections,
        roots,
        pads: Vec::new(),
        entry_regs: Default::default(),
    })
}

fn word(m: &Module, pc: u64) -> u64 {
    m.bytes_at(pc).and_then(|b| b.get(..4)).map_or(0, |w| {
        u64::from(u32::from_be_bytes([w[0], w[1], w[2], w[3]]))
    })
}

#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord)]
enum CallbackValue {
    High { bits: u32, def: u64 },
    Complete { addr: u32, def: u64 },
}

#[derive(Clone)]
enum CallbackFact {
    Agreed(CallbackValue),
    Disputed(BTreeSet<CallbackValue>),
}

impl CallbackFact {
    fn agreed(&self) -> Option<CallbackValue> {
        match self {
            Self::Agreed(v) => Some(*v),
            Self::Disputed(_) => None,
        }
    }

    fn possible(&self) -> impl Iterator<Item = CallbackValue> + '_ {
        let disputed = match self {
            Self::Agreed(_) => None,
            Self::Disputed(values) => Some(values),
        };
        self.agreed()
            .into_iter()
            .chain(disputed.into_iter().flatten().copied())
    }

    fn map(&self, f: impl Fn(CallbackValue) -> Option<CallbackValue>) -> Option<Self> {
        match self {
            Self::Agreed(v) => f(*v).map(Self::Agreed),
            Self::Disputed(values) => {
                let values: BTreeSet<_> = values.iter().copied().filter_map(f).collect();
                (!values.is_empty()).then_some(Self::Disputed(values))
            }
        }
    }

    fn meet(&mut self, other: Option<&Self>) -> bool {
        if let Self::Agreed(v) = self {
            if other.and_then(Self::agreed) == Some(*v) {
                return false;
            }
            *self = Self::Disputed(
                std::iter::once(*v)
                    .chain(other.into_iter().flat_map(Self::possible))
                    .collect(),
            );
            return true;
        }
        let Self::Disputed(values) = self else {
            unreachable!()
        };
        let before = values.len();
        values.extend(other.into_iter().flat_map(Self::possible));
        values.len() != before
    }
}

#[derive(Clone, Default)]
struct CallbackSpill {
    fact: Option<CallbackFact>,
    origins: BTreeSet<u64>,
}

impl CallbackSpill {
    fn meet(&mut self, other: Option<&Self>) -> bool {
        let mut changed = false;
        if let Some(fact) = &mut self.fact {
            if let Some(other) = other.and_then(|slot| slot.fact.as_ref()) {
                changed |= fact.meet(Some(other));
            } else {
                self.fact = None;
                changed = true;
            }
        }
        if let Some(other) = other {
            let before = self.origins.len();
            self.origins.extend(&other.origins);
            changed |= self.origins.len() != before;
        }
        changed
    }
}

type CallbackFrame = BTreeMap<relift_ir::Reg, Option<i32>>;

#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord)]
struct CallbackGlobal {
    base: Option<relift_ir::Reg>,
    offset: u32,
}

impl CallbackGlobal {
    fn d_form(
        w: u32,
        ra: relift_ir::Reg,
        regs: &BTreeMap<relift_ir::Reg, CallbackFact>,
        literals: &BTreeMap<relift_ir::Reg, u32>,
    ) -> Self {
        let offset = w as i16 as i32 as u32;
        let base = match regs.get(&ra).and_then(CallbackFact::agreed) {
            Some(CallbackValue::High { bits, .. }) => Some(bits),
            Some(CallbackValue::Complete { addr, .. }) => Some(addr),
            None => literals.get(&ra).copied(),
        };
        if ra == relift_cpu_ppc::regs::gpr(0) {
            Self { base: None, offset }
        } else if let Some(bits) = base {
            Self {
                base: None,
                offset: bits.wrapping_add(offset),
            }
        } else {
            Self {
                base: Some(ra),
                offset,
            }
        }
    }

    fn disjoint(self, store: Self, bytes: u32) -> bool {
        if self.base != store.base || bytes == 0 {
            return false;
        }
        if self.base.is_none() {
            let page = self.offset >> 12;
            if store.offset >> 12 != page || store.offset.wrapping_add(bytes - 1) >> 12 != page {
                return false;
            }
        }
        store.offset.wrapping_sub(self.offset) >= 4
            && self.offset.wrapping_sub(store.offset) >= bytes
    }
}

#[derive(Clone, Default)]
struct CallbackState {
    regs: BTreeMap<relift_ir::Reg, CallbackFact>,
    literals: BTreeMap<relift_ir::Reg, u32>,
    origins: BTreeMap<relift_ir::Reg, BTreeSet<u64>>,
    frame: CallbackFrame,
    spills: BTreeMap<i32, CallbackSpill>,
    globals: BTreeMap<CallbackGlobal, CallbackValue>,
    address_defs: BTreeSet<u64>,
}

impl CallbackState {
    fn entry() -> Self {
        Self {
            frame: BTreeMap::from([(relift_cpu_ppc::regs::gpr(1), Some(0))]),
            ..Self::default()
        }
    }

    fn meet(&mut self, other: &Self) -> bool {
        let before = self.literals.len();
        self.literals
            .retain(|r, value| other.literals.get(r) == Some(value));
        let mut changed = before != self.literals.len();
        for (r, fact) in &mut self.regs {
            changed |= fact.meet(other.regs.get(r));
        }
        for (&r, fact) in &other.regs {
            if let std::collections::btree_map::Entry::Vacant(e) = self.regs.entry(r) {
                e.insert(CallbackFact::Disputed(fact.possible().collect()));
                changed = true;
            }
        }
        for (&r, origins) in &other.origins {
            let have = self.origins.entry(r).or_default();
            let before = have.len();
            have.extend(origins);
            changed |= before != have.len();
        }
        for (r, offset) in &mut self.frame {
            if offset.is_some() && other.frame.get(r) != Some(offset) {
                *offset = None;
                changed = true;
            }
        }
        for &r in other.frame.keys() {
            if let std::collections::btree_map::Entry::Vacant(e) = self.frame.entry(r) {
                e.insert(None);
                changed = true;
            }
        }
        for (offset, slot) in &mut self.spills {
            changed |= slot.meet(other.spills.get(offset));
        }
        for (&offset, slot) in &other.spills {
            if let std::collections::btree_map::Entry::Vacant(entry) = self.spills.entry(offset) {
                let mut possible = CallbackSpill::default();
                possible.meet(Some(slot));
                entry.insert(possible);
                changed = true;
            }
        }
        let before = self.globals.len();
        self.globals
            .retain(|addr, value| other.globals.get(addr) == Some(value));
        changed |= self.globals.len() != before;
        let before = self.address_defs.len();
        self.address_defs.extend(&other.address_defs);
        changed || self.address_defs.len() != before
    }
}

fn callback_frame_address(
    b: &relift_ir::Block,
    value: relift_ir::Value,
    frame: &CallbackFrame,
    literals: &BTreeMap<relift_ir::Reg, u32>,
) -> Option<Option<i32>> {
    use relift_ir::{BinOp, Op};
    let address = |x| callback_frame_address(b, x, frame, literals);
    let constant = |v: relift_ir::Value| match b.insts[v.index()].op {
        Op::Const(n) => Some(n.get() as i32),
        Op::Get(r) => literals.get(&r).map(|&n| n as i32),
        _ => None,
    };
    match b.insts[value.index()].op {
        Op::Get(r) => frame.get(&r).copied(),
        Op::Extract(x, 0) | Op::Ext(_, x)
            if b.width_of(value).is_some_and(|w| w.bits() >= 32)
                && b.width_of(x).is_some_and(|w| w.bits() >= 32) =>
        {
            address(x)
        }
        Op::Bin(op @ (BinOp::Add | BinOp::Sub), x, y) => {
            if let Some(n) = constant(y) {
                return address(x).map(|off| {
                    off.and_then(|off| {
                        if op == BinOp::Add {
                            off.checked_add(n)
                        } else {
                            off.checked_sub(n)
                        }
                    })
                });
            }
            if op == BinOp::Add
                && let Some(n) = constant(x)
            {
                return address(y).map(|off| off.and_then(|off| off.checked_add(n)));
            }
            address(x).or_else(|| address(y)).map(|_| None)
        }
        Op::Bin(BinOp::Or, x, y) => {
            let (a, b) = (address(x), address(y));
            if a == b { a } else { a.or(b).map(|_| None) }
        }
        Op::Bin(BinOp::And, x, y) | Op::Select(_, x, y) => {
            address(x).or_else(|| address(y)).map(|_| None)
        }
        _ => None,
    }
}

fn apply_callback_frame_writes(
    frame: &mut CallbackFrame,
    spills: &mut BTreeMap<i32, CallbackSpill>,
    writes: impl IntoIterator<Item = (relift_ir::Reg, Option<Option<i32>>)>,
) {
    let sp = relift_cpu_ppc::regs::gpr(1);
    let old_sp = frame.get(&sp).copied().flatten();
    for (r, address) in writes {
        match address {
            Some(address) => {
                frame.insert(r, address);
            }
            None if r == sp => {
                frame.insert(sp, None);
            }
            None => {
                frame.remove(&r);
            }
        }
    }
    let new_sp = frame.get(&sp).copied().flatten();
    match (old_sp, new_sp) {
        (Some(old), Some(new)) if new > old => spills.retain(|&offset, _| offset >= new),
        (_, None) => spills.clear(),
        _ => {}
    }
}

const STACK_ARGUMENT_DEF: u64 = 1 << 32;

#[derive(Default)]
struct CallbackUses {
    roots: BTreeSet<u64>,
    outgoing: Vec<(u64, BTreeMap<i32, CallbackSpill>)>,
    stack_arguments_only: bool,
}

impl CallbackUses {
    fn pointer(&mut self, value: Option<CallbackValue>) {
        if let Some(CallbackValue::Complete { addr, def }) = value
            && addr.is_multiple_of(0x1000)
            && (!self.stack_arguments_only || def >= STACK_ARGUMENT_DEF)
        {
            self.roots.insert(u64::from(addr));
        }
    }
}

#[derive(Default)]
struct CallbackScan {
    vals: Vec<Option<CallbackFact>>,
    writes: Vec<(relift_ir::Reg, Option<CallbackFact>)>,
    origins: Vec<BTreeSet<u64>>,
    origin_writes: Vec<(relift_ir::Reg, BTreeSet<u64>)>,
}

impl CallbackScan {
    fn step(
        &mut self,
        w: u32,
        pc: u64,
        b: &relift_ir::Block,
        state: &mut CallbackState,
        mut uses: Option<&mut CallbackUses>,
    ) {
        use relift_cpu_ppc::regs;
        use relift_ir::{BinOp, Flow, Next, Op, Value};
        let CallbackState {
            regs,
            literals,
            origins: reg_origins,
            frame,
            spills,
            globals,
            address_defs,
        } = state;
        let frame_writes: Vec<_> = b
            .insts
            .iter()
            .filter_map(|inst| {
                if let Op::Set(r, value) = inst.op {
                    Some((r, callback_frame_address(b, value, frame, literals)))
                } else {
                    None
                }
            })
            .collect();
        if regs.is_empty()
            && literals.is_empty()
            && reg_origins.is_empty()
            && spills.is_empty()
            && globals.is_empty()
            && !matches!(w >> 26, 14 | 15)
        {
            apply_callback_frame_writes(frame, spills, frame_writes);
            return;
        }
        let Self {
            vals,
            writes,
            origins,
            origin_writes,
        } = self;
        let rt = regs::gpr(((w >> 21) & 31) as u8);
        let ra = regs::gpr(((w >> 16) & 31) as u8);
        let imm = w & 0xffff;
        let from_immediate = |source, dest, apply: fn(u32, u32) -> u32, imm| {
            let fact = regs.get(&source)?;
            let agreed = fact.agreed().is_some();
            fact.map(|v| match v {
                CallbackValue::High { bits, .. } => Some(CallbackValue::Complete {
                    addr: apply(bits, imm),
                    def: pc,
                }),
                CallbackValue::Complete { addr, def } if agreed => Some(CallbackValue::Complete {
                    addr: apply(addr, imm),
                    def,
                }),
                _ => None,
            })
            .map(|fact| (dest, fact))
        };
        let defined = match w >> 26 {
            15 if ra == regs::gpr(0) => Some((
                rt,
                CallbackFact::Agreed(CallbackValue::High {
                    bits: imm << 16,
                    def: pc,
                }),
            )),
            14 if ra != regs::gpr(0) => {
                from_immediate(ra, rt, u32::wrapping_add, imm as i16 as i32 as u32)
            }
            15 => from_immediate(ra, rt, u32::wrapping_add, imm << 16),
            24 => from_immediate(rt, ra, |bits, imm| bits | imm, imm),
            25 => from_immediate(rt, ra, |bits, imm| bits | imm, imm << 16),
            31 if (w >> 1) & 0x1ff == 40 => {
                let rb = regs::gpr(((w >> 11) & 31) as u8);
                literals
                    .get(&ra)
                    .and_then(|&subtrahend| from_immediate(rb, rt, u32::wrapping_sub, subtrahend))
            }
            _ => None,
        };
        let literal_write = match w >> 26 {
            14 if ra == regs::gpr(0) => Some((rt, imm as i16 as i32 as u32)),
            14 => literals
                .get(&ra)
                .map(|&x| (rt, x.wrapping_add(imm as i16 as i32 as u32))),
            15 if ra != regs::gpr(0) => literals.get(&ra).map(|&x| (rt, x.wrapping_add(imm << 16))),
            24 => literals.get(&rt).map(|&x| (ra, x | imm)),
            25 => literals.get(&rt).map(|&x| (ra, x | (imm << 16))),
            _ => None,
        };
        vals.clear();
        writes.clear();
        origins.clear();
        origin_writes.clear();
        for inst in &b.insts {
            let addr = match &inst.op {
                Op::Load { addr, .. }
                | Op::IoLoad { addr, .. }
                | Op::LoadExclusive { addr, .. }
                | Op::Store { addr, .. }
                | Op::IoStore { addr, .. }
                | Op::StoreExclusive { addr, .. }
                | Op::AtomicRmw { addr, .. }
                | Op::CompareSwap { addr, .. } => Some(*addr),
                Op::Intrinsic(call)
                    if matches!(
                        call.name,
                        relift_cpu_ppc::lift::LOAD_IF | relift_cpu_ppc::lift::STORE_IF
                    ) =>
                {
                    call.args.get(1).copied()
                }
                _ => None,
            };
            if let Some(addr) = addr {
                address_defs.extend(&origins[addr.index()]);
            }
            let stack_address = addr.and_then(|v| callback_frame_address(b, v, frame, literals));
            let stack_offset = stack_address.flatten();
            let global = || CallbackGlobal::d_form(w, ra, regs, literals);
            let global_reload = if stack_address.is_none()
                && w >> 26 == 32
                && matches!(inst.op, Op::Load { .. } | Op::IoLoad { .. })
                && inst.width == Some(relift_ir::Width::W32)
            {
                globals.get(&global()).copied()
            } else {
                None
            };
            if matches!(
                inst.op,
                Op::StoreExclusive { .. }
                    | Op::AtomicRmw { .. }
                    | Op::CompareSwap { .. }
                    | Op::Intrinsic(_)
            ) {
                globals.clear();
            }
            if !spills.is_empty() && stack_address.is_some() {
                match &inst.op {
                    Op::Store { .. } | Op::IoStore { .. } if stack_offset.is_none() => {
                        spills.clear()
                    }
                    Op::StoreExclusive { .. } | Op::AtomicRmw { .. } | Op::CompareSwap { .. } => {
                        spills.clear()
                    }
                    Op::Intrinsic(call) if call.name == relift_cpu_ppc::lift::STORE_IF => {
                        spills.clear()
                    }
                    _ => {}
                }
            }
            let stack_load = matches!(inst.op, Op::Load { .. } | Op::IoLoad { .. })
                && inst.width == Some(relift_ir::Width::W32);
            let reloaded = stack_offset
                .filter(|_| stack_load)
                .and_then(|off| spills.get(&off));
            let at_origin = |v: Value| &origins[v.index()];
            let mut derived = BTreeSet::new();
            match inst.op {
                Op::Get(r) => derived.extend(reg_origins.get(&r).into_iter().flatten()),
                Op::Set(r, v) => origin_writes.push((r, at_origin(v).clone())),
                Op::Un(_, v) | Op::Extract(v, _) | Op::Ext(_, v) => {
                    derived.extend(at_origin(v));
                }
                Op::Bin(_, x, y) | Op::Concat(x, y) | Op::Select(_, x, y) => {
                    derived.extend(at_origin(x));
                    derived.extend(at_origin(y));
                }
                _ => {
                    derived.extend(reloaded.into_iter().flat_map(|slot| &slot.origins));
                    if let Some(CallbackValue::Complete { def, .. }) = global_reload {
                        derived.insert(def);
                    }
                }
            }
            origins.push(derived);
            let at = |v: Value| vals[v.index()].as_ref();
            let value = match inst.op {
                Op::Get(r) => regs.get(&r).cloned(),
                Op::Set(r, v) => {
                    writes.push((r, at(v).cloned()));
                    None
                }
                Op::Store { value, .. } | Op::IoStore { value, .. } => {
                    let bits = b.width_of(value).map_or(0, relift_ir::Width::bits);
                    if let Some(off) = stack_offset {
                        let lo = i64::from(off);
                        let hi = lo + i64::from(bits.div_ceil(8));
                        spills.retain(|&existing, _| {
                            let existing = i64::from(existing);
                            existing + 4 <= lo || existing >= hi
                        });
                        if bits == 32 && off % 4 == 0 {
                            let fact = at(value).cloned();
                            let origins = origins[value.index()].clone();
                            if fact.is_some() || !origins.is_empty() {
                                spills.insert(off, CallbackSpill { fact, origins });
                            }
                        }
                    }
                    if stack_address.is_none() && matches!(w >> 26, 36..=39 | 44..=45) {
                        let addr = global();
                        globals.retain(|&slot, _| slot.disjoint(addr, bits.div_ceil(8)));
                        if w >> 26 == 36
                            && bits == 32
                            && addr.offset.is_multiple_of(4)
                            && let Some(value @ CallbackValue::Complete { .. }) =
                                at(value).and_then(CallbackFact::agreed)
                        {
                            globals.insert(addr, value);
                        }
                    } else {
                        globals.clear();
                    }
                    if bits == 32
                        && stack_address.is_none()
                        && let Some(uses) = uses.as_deref_mut()
                    {
                        let candidate = at(value).and_then(CallbackFact::agreed);
                        if let Some(CallbackValue::Complete { def, .. }) = candidate
                            && !address_defs.contains(&def)
                        {
                            uses.pointer(candidate);
                        }
                    }
                    None
                }
                Op::Extract(v, 0) | Op::Ext(_, v)
                    if inst.width.is_some_and(|w| w.bits() >= 32)
                        && b.width_of(v).is_some_and(|w| w.bits() >= 32) =>
                {
                    at(v).cloned()
                }
                Op::Bin(BinOp::Or, x, y) if x == y => at(x).cloned(),
                Op::Bin(BinOp::Or, x, y) => match (at(x), at(y)) {
                    (Some(a), Some(b)) if a.agreed().is_some() && a.agreed() == b.agreed() => {
                        Some(a.clone())
                    }
                    (Some(a), Some(b)) => a
                        .map(|v| b.possible().any(|w| v == w).then_some(v))
                        .map(|v| CallbackFact::Disputed(v.possible().collect())),
                    _ => None,
                },
                _ => reloaded
                    .and_then(|slot| slot.fact.clone())
                    .or_else(|| global_reload.map(CallbackFact::Agreed)),
            };
            vals.push(value);
        }
        if let Next::Dynamic(v) = b.exit.next {
            let mut targets = vec![v];
            while let Some(v) = targets.pop() {
                match b.insts[v.index()].op {
                    Op::Select(_, taken, otherwise) => targets.extend([taken, otherwise]),
                    Op::Extract(x, 0) | Op::Ext(_, x)
                        if b.width_of(v).is_some_and(|w| w.bits() >= 32)
                            && b.width_of(x).is_some_and(|w| w.bits() >= 32) =>
                    {
                        targets.push(x);
                    }
                    Op::Concat(hi, lo)
                        if b.width_of(lo) == Some(relift_ir::Width::new(2))
                            && matches!(b.insts[lo.index()].op, Op::Const(k) if k.get() == 0) =>
                    {
                        if let Op::Extract(x, 2) = b.insts[hi.index()].op {
                            targets.push(x);
                        }
                    }
                    Op::Bin(BinOp::And, x, y) if matches!(b.insts[y.index()].op, Op::Const(k) if matches!(k.get(), 0xffff_fffc | 0xffff_ffff_ffff_fffc)) =>
                    {
                        targets.push(x);
                    }
                    _ => {
                        if let Some(uses) = uses.as_deref_mut() {
                            uses.pointer(vals[v.index()].as_ref().and_then(CallbackFact::agreed));
                        }
                    }
                }
            }
        }
        apply_callback_frame_writes(frame, spills, frame_writes);
        for (r, v) in writes.drain(..) {
            globals.retain(|addr, _| addr.base != Some(r));
            literals.remove(&r);
            if let Some(v) = v {
                regs.insert(r, v);
            } else {
                regs.remove(&r);
            }
        }
        if let Some((r, literal)) = literal_write {
            literals.insert(r, literal);
        }
        for (r, origin) in origin_writes.drain(..) {
            if origin.is_empty() {
                reg_origins.remove(&r);
            } else {
                reg_origins.insert(r, origin);
            }
        }
        if let Some((r, v)) = defined {
            let defs: BTreeSet<_> = v
                .possible()
                .filter_map(|value| match value {
                    CallbackValue::Complete { def, .. } => Some(def),
                    _ => None,
                })
                .collect();
            if defs.is_empty() {
                reg_origins.remove(&r);
            } else {
                reg_origins.entry(r).or_default().extend(defs);
            }
            regs.insert(r, v);
        }
        if matches!(b.exit.flow, Flow::Call { .. }) {
            for n in 3..=10 {
                let arg = regs.get(&regs::gpr(n)).and_then(CallbackFact::agreed);
                if let Some(CallbackValue::Complete { def, .. }) = arg
                    && !address_defs.contains(&def)
                    && let Some(uses) = uses.as_deref_mut()
                {
                    uses.pointer(arg);
                }
            }
            if let Some(uses) = uses
                && !uses.stack_arguments_only
                && let Next::Const(target) = b.exit.next
                && let Some(sp) = frame.get(&regs::gpr(1)).copied().flatten()
            {
                let slots: BTreeMap<_, _> = spills
                    .iter()
                    .filter_map(|(&slot, spill)| {
                        let offset = slot.checked_sub(sp)?;
                        let CallbackValue::Complete { addr, def } =
                            spill.fact.as_ref()?.agreed()?
                        else {
                            return None;
                        };
                        if offset < 8 || address_defs.contains(&def) {
                            return None;
                        }
                        let def = STACK_ARGUMENT_DEF | u64::from(offset as u32);
                        Some((
                            offset,
                            CallbackSpill {
                                fact: Some(CallbackFact::Agreed(CallbackValue::Complete {
                                    addr,
                                    def,
                                })),
                                origins: BTreeSet::from([def]),
                            },
                        ))
                    })
                    .collect();
                if !slots.is_empty() {
                    uses.outgoing.push((target, slots));
                }
            }
        }
    }
}

fn scan_callback_function(
    m: &Module,
    f: &relift_analyze::Function,
    entries: &BTreeSet<u64>,
    functions: &BTreeMap<u64, relift_analyze::Function>,
    entry_spills: BTreeMap<i32, CallbackSpill>,
    mut uses: CallbackUses,
) -> CallbackUses {
    use relift_ir::{Flow, Next};
    use std::collections::{HashMap, hash_map::Entry};

    let mut scan = CallbackScan::default();
    let mut work = f.pads.clone();
    work.insert(f.entry);
    let mut incoming: HashMap<_, CallbackState> = work
        .iter()
        .map(|&pc| (pc, CallbackState::entry()))
        .collect();
    incoming.get_mut(&f.entry).expect("function entry").spills = entry_spills;
    while let Some(pc) = work.pop_first() {
        let Some(i @ Insn::Lifted(b)) = f.insts.get(&pc) else {
            continue;
        };
        let mut out = incoming[&pc].clone();
        match b.exit.flow {
            Flow::Call { .. } => {
                let mut next = CallbackState::entry();
                if !out.spills.is_empty()
                    && let Next::Const(target) = b.exit.next
                    && let Some(callee) = functions.get(&target)
                    && matches!(callee.insts.get(&target), Some(Insn::Lifted(_)))
                    && word(m, target) == 0x4e80_0020
                {
                    next.frame = out.frame;
                    next.spills = out.spills;
                    next.address_defs = out.address_defs;
                }
                out = next;
            }
            Flow::Trap(_) => out = CallbackState::entry(),
            _ => scan.step(word(m, pc) as u32, pc, b, &mut out, None),
        }
        let succ = relift_analyze::successors(m, entries, f.entry, i);
        for to in succ
            .into_iter()
            .chain(f.tables.get(&pc).into_iter().flatten().copied())
        {
            if !f.insts.contains_key(&to) {
                continue;
            }
            match incoming.entry(to) {
                Entry::Occupied(mut e) => {
                    if e.get_mut().meet(&out) {
                        work.insert(to);
                    }
                }
                Entry::Vacant(e) => {
                    e.insert(out.clone());
                    work.insert(to);
                }
            }
        }
    }

    for (pc, mut state) in incoming {
        if let Some(Insn::Lifted(b)) = f.insts.get(&pc) {
            scan.step(word(m, pc) as u32, pc, b, &mut state, Some(&mut uses));
        }
    }
    uses
}

fn page_callbacks(
    m: &Module,
    f: &relift_analyze::Function,
    entries: &BTreeSet<u64>,
    functions: &BTreeMap<u64, relift_analyze::Function>,
) -> impl Iterator<Item = u64> {
    let mut uses = scan_callback_function(
        m,
        f,
        entries,
        functions,
        BTreeMap::new(),
        CallbackUses::default(),
    );
    for (target, slots) in uses.outgoing {
        if let Some(callee) = functions.get(&target) {
            let callee_uses = scan_callback_function(
                m,
                callee,
                entries,
                functions,
                slots,
                CallbackUses {
                    stack_arguments_only: true,
                    ..CallbackUses::default()
                },
            );
            uses.roots.extend(callee_uses.roots);
        }
    }
    uses.roots.into_iter()
}

/// `m` with a root at every DOL code address whose physical alias (the
/// address with translation off, `addr & 0x3FFFFFFF`) appears as a
/// constant in the lifted code, to a fixed point: code entered with
/// translation off, as libogc's `PPCEarlyInit` enters `PPCEarlyInitImpl`
/// by an `rfi` to `0x33C0`, is reached only through such a constant. The
/// runtime runs a physical entry with the lifted code of its cached alias.
pub fn with_physical_roots(fe: &Gekko, m: Module) -> Module {
    physical_roots(fe, m, &mut |_, _| {})
}

pub(crate) fn discover(
    fe: &Gekko,
    m: &Module,
    on: &mut dyn FnMut(&str, usize),
) -> relift_analyze::Analysis {
    relift_analyze::discover_with(fe, m, &mut |event| {
        if let relift_analyze::Progress::Found { .. } = event {
            on(&m.name, 1);
        }
    })
}

fn physical_roots(fe: &Gekko, mut m: Module, on: &mut dyn FnMut(&str, usize)) -> Module {
    use std::collections::BTreeSet;
    let mut have: BTreeSet<u64> = m.roots.iter().map(|r| r.addr).collect();
    loop {
        let a = discover(fe, &m, on);
        let mut candidates = BTreeSet::new();
        let mut callbacks = BTreeSet::new();
        let entries = a.functions.keys().copied().collect();
        for f in a.functions.values() {
            callbacks.extend(page_callbacks(&m, f, &entries, &a.functions));
            // Constants built over several instructions (`lis`/`ori`) count
            // too: registers set to a known constant carry to the next
            // instruction in address order (a heuristic, never wrong code).
            let mut known: BTreeMap<u16, u64> = BTreeMap::new();
            for i in f.insts.values() {
                let Insn::Lifted(b) = i else { continue };
                let mut vals: Vec<Option<u64>> = Vec::with_capacity(b.insts.len());
                for inst in &b.insts {
                    use relift_ir::{BinOp, Op};
                    let v = match &inst.op {
                        Op::Const(k) => u64::try_from(k.get()).ok(),
                        Op::Get(r) => known.get(&r.0).copied(),
                        Op::Bin(op, x, y) => {
                            let at = |v: &relift_ir::Value| vals.get(v.index()).copied().flatten();
                            match (op, at(x), at(y)) {
                                (BinOp::Or, Some(x), Some(y)) => Some(x | y),
                                (BinOp::Add, Some(x), Some(y)) => Some(x.wrapping_add(y)),
                                _ => None,
                            }
                        }
                        _ => None,
                    };
                    if let Op::Set(r, x) = &inst.op {
                        match vals.get(x.index()).copied().flatten() {
                            Some(k) => known.insert(r.0, k),
                            None => known.remove(&r.0),
                        };
                    }
                    vals.push(v);
                    let Some(k) = v else { continue };
                    if k != 0 && k < u64::from(crate::boot::MEM1_SIZE as u32) && k % 4 == 0 {
                        candidates.insert(0x8000_0000 | k);
                    }
                }
            }
        }
        let mut added = false;
        candidates.extend(&callbacks);
        for alias in candidates {
            if have.insert(alias)
                && if callbacks.contains(&alias) {
                    m.is_code(alias) && lifts(m.base, &m.image, alias)
                } else {
                    plausible_entry(&m, alias)
                }
            {
                m.roots.push(Root {
                    addr: alias,
                    kind: RootKind::Entry,
                    name: None,
                });
                added = true;
            }
        }
        if !added {
            return m;
        }
    }
}

/// The runs of text no function of `a` covers whose first word lifts: a
/// diagnostic only (code nothing the analysis follows reaches, or data
/// kept in text). Nothing is lifted from them.
pub fn uncovered(m: &Module, a: &relift_analyze::Analysis) -> Vec<(u64, u64)> {
    use std::collections::BTreeSet;
    let mut covered: BTreeSet<u64> = BTreeSet::new();
    for f in a.functions.values() {
        for (&pc, i) in &f.insts {
            let len = match i {
                Insn::Lifted(b) => u64::from(b.len),
                Insn::Failed(_) => 4,
            };
            covered.extend((pc..pc + len).step_by(4));
        }
    }
    let mut out = Vec::new();
    for s in m.sections.iter().filter(|s| s.kind == SectionKind::Code) {
        let mut pc = s.addr;
        let end = s.addr + s.size;
        while pc + 4 <= end {
            if covered.contains(&pc) {
                pc += 4;
                continue;
            }
            let lo = pc;
            while pc + 4 <= end && !covered.contains(&pc) {
                pc += 4;
            }
            if lifts(m.base, &m.image, lo) && m.bytes_at(lo).is_some_and(|w| w[..4] != [0; 4]) {
                out.push((lo, pc));
            }
        }
    }
    out
}

/// The C file of the traced regions.
pub(crate) fn traced_c(code: &BTreeMap<u32, Vec<u8>>, prefix: &str) -> String {
    let mut s = String::from("#include \"gcmain.h\"\n");
    for (i, (_, b)) in code.iter().enumerate() {
        s.push_str(&format!("static const uint8_t traced_{i}[] = {{"));
        for x in b {
            s.push_str(&format!("{x},"));
        }
        s.push_str("};\n");
    }
    s.push_str(&format!(
        "const rl_gc_code_region rl_{prefix}_traced[{}] = {{",
        code.len().max(1)
    ));
    for (i, (a, b)) in code.iter().enumerate() {
        s.push_str(&format!("{{{a:#x}u, {}u, traced_{i}}},", b.len()));
    }
    if code.is_empty() {
        s.push_str("{0u, 0u, 0}");
    }
    s.push_str(&format!(
        "}};\nconst uint32_t rl_{prefix}_traced_count = {}u;\n",
        code.len()
    ));
    s
}

/// Whether the word at `a` lifts as an instruction: a pointer that lands on
/// data kept in a text section (libogc's argv block after `__app_start`'s
/// branch) is no code address.
fn lifts(base: u64, image: &[u8], a: u64) -> bool {
    let at = (a - base) as usize;
    image
        .get(at..at + 4)
        .is_some_and(|w| Gekko::default().lift(w, a).is_ok())
}

fn split_inline_tables(m: &Module, entry: u64) -> Vec<Section> {
    let mut out = Vec::new();
    for s in &m.sections {
        if s.kind != SectionKind::Code {
            out.push(*s);
            continue;
        }
        let mut start = s.addr;
        let end = s.addr + s.size;
        for pc in (s.addr + 8..end).step_by(4) {
            if pc < start + 8 || word(m, pc) != 0x4e80_0420 {
                continue;
            }
            let load = word(m, pc - 8);
            let ctr = word(m, pc - 4);
            if load & 0xfc00_07ff != 0x7c00_002e
                || ctr & 0xfc1f_ffff != 0x7c09_03a6
                || (load ^ ctr) & 0x03e0_0000 != 0
            {
                continue;
            }
            let table = pc + 4;
            let mut next = table;
            let mut limit = end;
            while next + 4 <= limit {
                let target = word(m, next);
                if !target.is_multiple_of(4) || !m.is_code(target) {
                    break;
                }
                if target >= table {
                    limit = limit.min(target);
                }
                next += 4;
            }
            if next < table + 8 || next > limit || (table..next).contains(&entry) {
                continue;
            }
            out.push(Section {
                addr: start,
                size: table - start,
                kind: SectionKind::Code,
            });
            out.push(Section {
                addr: table,
                size: next - table,
                kind: SectionKind::ReadOnly,
            });
            start = next;
        }
        if start < end {
            out.push(Section {
                addr: start,
                size: end - start,
                kind: SectionKind::Code,
            });
        }
    }
    out
}

fn in_string(m: &Module, addr: u64) -> bool {
    let printable = |b: &u8| b.is_ascii_graphic() || *b == b' ';
    let mut start = addr;
    while start >= m.base + 4
        && (word(m, start - 4) as u32)
            .to_be_bytes()
            .iter()
            .all(printable)
    {
        start -= 4;
    }
    if start < m.base + 4 {
        return false;
    }
    let prev = word(m, start - 4);
    if !matches!(prev, 0x4e80_0020 | 0x4e80_0420) && prev & 0xfc00_0001 != 0x4800_0000 {
        return false;
    }
    let Some(bytes) = m.bytes_at(start) else {
        return false;
    };
    let len = bytes.iter().take_while(|b| printable(b)).count();
    len >= 8 && addr - start < len as u64 && bytes.get(len) == Some(&0)
}

pub(crate) fn plausible_entry(m: &Module, addr: u64) -> bool {
    use relift_cpu_ppc::{Encoding, Profile, decode};

    if !m.is_code(addr) || in_string(m, addr) {
        return false;
    }
    let mut pc = addr;
    while m.is_code(pc) {
        let w = word(m, pc) as u32;
        match decode(w, Profile::Gekko) {
            Err(_) => return false,
            Ok(Encoding::B | Encoding::Rfi) => return true,
            Ok(Encoding::Bc | Encoding::Bclr | Encoding::Bcctr) if (w >> 21) & 0x14 == 0x14 => {
                return true;
            }
            _ => pc += 4,
        }
    }
    false
}

fn data_pointers(m: &Module) -> Vec<Root> {
    let mut seen = std::collections::BTreeSet::new();
    for s in m.sections.iter().filter(|s| s.kind == SectionKind::Data) {
        let from = (s.addr - m.base) as usize;
        let bytes = &m.image[from..from + s.size as usize];
        for w in bytes.as_chunks::<4>().0 {
            let a = u64::from(u32::from_be_bytes(*w));
            if a % 4 == 0 && plausible_entry(m, a) {
                seen.insert(a);
            }
        }
    }
    seen.into_iter()
        .map(|addr| Root {
            addr,
            kind: RootKind::Pointer,
            name: None,
        })
        .collect()
}

/// Lifts the DOL in `file` into one C unit named `rl_gc_unit`, with the
/// code its start-up writes to the vectors (when the boot trace reaches its
/// stop) lifted at its destination in the same unit.
///
/// # Errors
///
/// The file is not a DOL.
pub fn lift(file: &[u8]) -> Result<Lifted, dol::Error> {
    lift_named(file, "gc", "dol", &[])
}

/// Lift a standalone Wii DOL using the Broadway CPU profile.
///
/// # Errors
/// The file is not a valid DOL.
pub fn lift_wii(file: &[u8]) -> Result<Lifted, dol::Error> {
    with_dol(
        file,
        &[],
        Gekko::broadway(),
        &mut |_, _| {},
        |fe, analyses, traced, failure| {
            let gaps = uncovered(analyses[0].0, &analyses[0].1);
            emit(fe, analyses, "gc", "dol", traced, failure, gaps)
        },
    )
}

/// Lift another DOL-shaped module into the same executable. Give each module
/// a distinct `id` and output directory. Its exported tables are
/// `rl_gc_m{id}_unit`, `rl_gc_m{id}_traced` and `rl_gc_m{id}_traced_count`;
/// functions use `gc_m{id}_` even when guest addresses overlap.
///
/// # Errors
///
/// The file is not a DOL.
pub fn lift_module(file: &[u8], id: u32) -> Result<Lifted, dol::Error> {
    lift_named(file, &format!("gc_m{id}"), &format!("module{id}"), &[])
}

/// Lift a DOL including entries referenced only by REL imports. Compile
/// each value in `modules` separately with [`lift_rel`]. Include the emitted
/// `rels.h` and call `rl_gc_register_rels()` before `rl_gc_main`.
///
/// # Errors
/// The DOL or a REL is invalid or its ID differs from the map key.
pub fn lift_with_rels(file: &[u8], modules: &BTreeMap<u32, Vec<u8>>) -> Result<Lifted, String> {
    let (roots, header) = registry(modules)?;
    let mut lifted = lift_named(file, "gc", "dol", &roots).map_err(|e| e.to_string())?;
    lifted.output.files.push(relift_emit::File {
        name: "rels.h".into(),
        text: header,
        fns: Vec::new(),
    });
    Ok(lifted)
}

pub(crate) fn registry(modules: &BTreeMap<u32, Vec<u8>>) -> Result<(Vec<u64>, String), String> {
    use std::fmt::Write;
    let mut roots = std::collections::BTreeSet::new();
    let mut header = String::from("#pragma once\n#include \"gcmain.h\"\n");
    let mut entries = String::new();
    for (&id, bytes) in modules {
        let rel = relift_gc_formats::rel::Rel::parse(bytes)?;
        if rel.id != id {
            return Err("REL key does not match its ID".into());
        }
        for imp in rel.imports.iter().filter(|i| i.id == 0) {
            roots.extend(imp.patches.iter().map(|p| u64::from(p.addend)));
        }
        let _ = writeln!(
            header,
            "extern const rl_unit rl_gc_m{id}_unit;\nextern uint32_t rl_gc_m{id}_base;"
        );
        let _ = writeln!(
            entries,
            "        {{ {id}u, &rl_gc_m{id}_unit, &rl_gc_m{id}_base }},"
        );
    }
    let _ = writeln!(
        header,
        "static inline void rl_gc_register_rels(void)\n{{\n    static const rl_gc_rel modules[] = {{\n{entries}        {{ 0 }}\n    }};\n    rl_gc_rel_set(modules, {}u);\n}}",
        modules.len()
    );
    Ok((roots.into_iter().collect(), header))
}

fn lift_named(
    file: &[u8],
    prefix: &str,
    name: &str,
    imports: &[u64],
) -> Result<Lifted, dol::Error> {
    with_dol(
        file,
        imports,
        Gekko::default(),
        &mut |_, _| {},
        |fe, analyses, traced, failure| {
            let gaps = uncovered(analyses[0].0, &analyses[0].1);
            emit(fe, analyses, prefix, name, traced, failure, gaps)
        },
    )
}

pub(crate) type Analyses<'a> = [(&'a Module, relift_analyze::Analysis)];

/// Share discovery and vector tracing between in-memory and cached emission.
pub(crate) fn with_dol<T>(
    file: &[u8],
    imports: &[u64],
    fe: Gekko,
    on: &mut dyn FnMut(&str, usize),
    consume: impl FnOnce(&Gekko, &Analyses<'_>, BTreeMap<u32, Vec<u8>>, Option<String>) -> T,
) -> Result<T, dol::Error> {
    let mut m = module(file)?;
    for &addr in imports {
        if addr.is_multiple_of(4) && m.is_code(addr) && lifts(m.base, &m.image, addr) {
            m.roots.push(Root {
                addr,
                kind: RootKind::Pointer,
                name: None,
            });
        }
    }
    let (traced, trace_failure) = match crate::trace::trace(file) {
        Ok(b) => (b.code, None),
        Err(e) => (BTreeMap::new(), Some(e.to_string())),
    };
    let vm = traced_module(&traced);
    let m = physical_roots(&fe, m, on);
    let mut analyses = vec![(&m, discover(&fe, &m, on))];
    if let Some(v) = &vm {
        analyses.push((v, discover(&fe, v, on)));
    }
    Ok(consume(&fe, &analyses, traced, trace_failure))
}

pub(crate) fn functions<'a>(
    analyses: &'a Analyses<'_>,
    prefix: &str,
) -> Vec<relift_emit::Function<'a>> {
    let mut functions: Vec<relift_emit::Function<'_>> = analyses
        .iter()
        .flat_map(|(m, a)| a.functions.values().map(move |f| (*m, f)))
        .map(|(m, f)| relift_emit::Function {
            entry: f.entry,
            name: format!("{prefix}_{:08x}", f.entry),
            guest_name: f.name.clone(),
            span: f.span(4),
            insts: f
                .insts
                .iter()
                .map(|(&pc, i)| {
                    let e = match i {
                        Insn::Lifted(b) => relift_emit::Insn::Lifted {
                            block: b,
                            raw: word(m, pc),
                        },
                        Insn::Failed(e) => relift_emit::Insn::Failed(e),
                    };
                    (pc, e)
                })
                .collect(),
            tables: f.tables.clone(),
            pads: f.pads.clone(),
            guesses: BTreeMap::new(),
            entries: BTreeMap::new(),
        })
        .collect();
    // The unit's function map is sorted by guest address: the vectors
    // (physical 0x100 up) come before the DOL (0x80000000 up).
    functions.sort_by_key(|f| f.entry);
    functions
}

pub(crate) fn options(base: u64, prefix: &str, name: &str) -> Options {
    Options {
        unit_name: name.into(),
        unit_symbol: format!("rl_{prefix}_unit"),
        module_base: base,
        io_map: io_map(),
        // rfi returns to SRR0, any instruction (an interrupted one, or a
        // label the program set), so every instruction is an entry, as on
        // the N64: still lifted code, never interpreted.
        enter_anywhere: Some(u64::MAX),
        entry_ranges: true,
        ..Options::default()
    }
}

fn emit(
    fe: &Gekko,
    analyses: &[(&Module, relift_analyze::Analysis)],
    prefix: &str,
    name: &str,
    traced: BTreeMap<u32, Vec<u8>>,
    trace_failure: Option<String>,
    gaps: Vec<(u64, u64)>,
) -> Lifted {
    let functions = functions(analyses, prefix);
    let opts = options(analyses[0].0.base, prefix, name);
    let mut output = relift_emit::emit(fe, &functions, &[], &opts);
    output.files.push(relift_emit::File {
        name: "traced.c".into(),
        text: traced_c(&traced, prefix),
        fns: Vec::new(),
    });
    Lifted {
        output,
        traced,
        uncovered: gaps,
        trace_failure,
        functions: functions.len(),
        failures: analyses
            .iter()
            .flat_map(|(_, a)| a.functions.values())
            .flat_map(|f| f.insts.iter())
            .filter_map(|(&pc, i)| match i {
                Insn::Failed(e) => Some((pc, format!("{:#010x}: {}", e.insn, e.message))),
                Insn::Lifted(_) => None,
            })
            .collect(),
    }
}
