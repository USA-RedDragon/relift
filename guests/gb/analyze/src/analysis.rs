//! The driver: roots, the fixpoint over functions, RAM pointers and
//! summaries, and the report.

use std::cell::RefCell;
use std::collections::{BTreeMap, BTreeSet};
use std::fmt;

use relift_gb_formats::banks::{ROM_BANK_SIZE, RomMap};
use relift_gb_formats::{Cartridge, Error as FormatError};

use crate::bankmodel::BankModel;
use crate::func::{self, CellInfo, CopyLoop, Dep, Env, Outcome, Store, Summary};
use crate::fx::{FxMap, FxSet};
use crate::image::Image;
use crate::loc::Loc;
use crate::report::{
    BankCoverage, Edge, Function, Origin, RamCode, Report, TableBound, Trampoline, Unresolved,
    UnresolvedKind,
};
use crate::state::{Bv, State, Val};

/// Why an image cannot be analyzed.
#[derive(Debug)]
pub enum AnalyzeError {
    /// The header does not parse.
    Format(FormatError),
}

impl fmt::Display for AnalyzeError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            AnalyzeError::Format(e) => write!(f, "{e}"),
        }
    }
}

impl std::error::Error for AnalyzeError {}

const VECTORS: [u16; 13] = [
    0x00, 0x08, 0x10, 0x18, 0x20, 0x28, 0x30, 0x38, 0x40, 0x48, 0x50, 0x58, 0x60,
];
const MAX_PROCESS: usize = 200_000;
const MAX_RESTARTS: usize = 8;
const STEP_BUDGET: usize = 2_000_000;

fn reg_name(i: usize) -> char {
    ['A', 'B', 'C', 'D', 'E', 'H', 'L'][i % 7]
}

/// Find the functions of the image `rom`.
///
/// # Errors
///
/// The header does not parse, or the mapper's ROM banking is not modelled.
pub fn analyze(rom: &[u8]) -> Result<Report, AnalyzeError> {
    analyze_with(rom, &[])
}

/// As [`analyze`], with more roots: ROM locations the program is known to
/// have run (`Origin::Seen`). Locations outside the ROM or its windows are
/// left out.
///
/// # Errors
///
/// As [`analyze`].
pub fn analyze_with(rom: &[u8], seen: &[Loc]) -> Result<Report, AnalyzeError> {
    let mut seen = seen.to_vec();
    for _ in 0..MAX_CONFLICT_ROUNDS {
        let report = analyze_once(rom, &seen)?;
        let code: FxSet<Loc> = report
            .functions
            .values()
            .flat_map(|f| f.body.keys().copied())
            .collect();
        let more: Vec<Loc> = report
            .ram_ops
            .roots
            .iter()
            .filter(|l| !code.contains(l) && !seen.contains(l))
            .copied()
            .collect();
        if more.is_empty() {
            return Ok(report);
        }
        seen.extend(more);
    }
    analyze_once(rom, &seen)
}

/// Rounds of [`analyze_with`] that add the ROM locations the CPU may run
/// from after it ran bytes an OAM DMA put on the bus, found by the last.
const MAX_CONFLICT_ROUNDS: usize = 4;

fn analyze_once(rom: &[u8], seen: &[Loc]) -> Result<Report, AnalyzeError> {
    let banks = rom.len().div_ceil(RomMap::for_rom(rom).bank_bytes()).max(1);
    crate::bankmodel::reset_mappings();
    let shared = rustyboi_core_lib::cartridge::Cartridge::probe_rom_mapping(rom)
        .ok()
        .flatten();
    let (name, model) = if let Some(mapping) = shared {
        (mapping.name(), BankModel::shared(mapping))
    } else {
        match Cartridge::parse(rom) {
            Ok(cart) => {
                let kind = cart.mapper();
                (
                    kind.name(),
                    BankModel::new(kind, banks)
                        .unwrap_or_else(|| BankModel::opaque(banks))
                        .with_ram_banks(cart.header.layout.ram_banks),
                )
            }
            Err(FormatError::UnknownCartridgeType(_)) => ("unknown", BankModel::opaque(banks)),
            Err(e) => return Err(AnalyzeError::Format(e)),
        }
    };
    crate::state::reset_pools();
    let mut limits: FxMap<Loc, usize> = FxMap::default();
    for _ in 0..MAX_RESTARTS {
        let d = Driver::discover(model, rom, seen, &limits);
        let fences = d.fences();
        if fences.is_empty() {
            return Ok(d.report(rom, name, banks));
        }
        for (t, n) in fences {
            let m = limits.entry(t).or_insert(n);
            *m = (*m).min(n);
        }
    }
    Ok(Driver::discover(model, rom, seen, &limits).report(rom, name, banks))
}

impl<'a> Driver<'a> {
    fn discover(
        model: BankModel,
        rom: &'a [u8],
        seen: &[Loc],
        limits: &'a FxMap<Loc, usize>,
    ) -> Self {
        let run = |model| {
            let mut d = Self::new(model, Image::new(rom), limits);
            d.seed(rom, seen);
            d.solve();
            d.switch_roots();
            d
        };
        let d = run(model);
        if model.lower_shift().is_some()
            && (seen.iter().any(|l| l.addr < 0x4000 && l.bank != 0)
                || d.outcomes().any(|o| o.mbc1_mode_probe))
        {
            let mapped = run(model.with_mbc1_lower());
            if mapped.outcomes().any(|o| o.mbc1_mapped_lower) {
                return mapped;
            }
        }
        d
    }

    fn outcomes(&self) -> impl Iterator<Item = &Outcome> {
        self.results
            .values()
            .flat_map(|(alone, root)| std::iter::once(alone).chain(root.iter()))
    }

    fn new(model: BankModel, image: Image<'a>, limits: &'a FxMap<Loc, usize>) -> Driver<'a> {
        Driver {
            model,
            image,
            limits,
            table_log: BTreeSet::new(),
            probes: RefCell::new(FxMap::default()),
            called: FxSet::default(),
            steps: 0,
            entries: BTreeMap::new(),
            roots: BTreeMap::new(),
            results: FxMap::default(),
            inline_bodies: FxMap::default(),
            summaries: FxMap::default(),
            cells: FxMap::default(),
            shadows: FxSet::default(),
            known: FxSet::default(),
            dependents: FxMap::default(),
            cell_dependents: FxMap::default(),
            dirty: Vec::new(),
            queued: FxSet::default(),
        }
    }

    /// Tables bounded by the run of code pointers whose rows overlap code
    /// found later: the row where each must stop.
    fn fences(&self) -> Vec<(Loc, usize)> {
        let mut bytes: FxSet<Loc> = FxSet::default();
        for (alone, root) in self.results.values() {
            for o in std::iter::once(alone).chain(root.iter()) {
                for (l, n) in &o.body {
                    for k in 0..u16::from(*n) {
                        bytes.insert(Loc {
                            addr: l.addr.wrapping_add(k),
                            ..*l
                        });
                    }
                }
            }
        }
        for (l, n) in self
            .inline_bodies
            .values()
            .flat_map(|m| m.values())
            .flatten()
        {
            for k in 0..u16::from(*n) {
                bytes.insert(Loc {
                    addr: l.addr.wrapping_add(k),
                    ..*l
                });
            }
        }
        let mut out = Vec::new();
        {
            {
                for t in self.table_log.iter().filter(|t| t.bound == TableBound::Run) {
                    let step = u16::from(t.step.max(1));
                    for i in 1..t.rows {
                        let a = t.table.addr.wrapping_add(step.wrapping_mul(i as u16));
                        let at = |x: u16| Loc { addr: x, ..t.table };
                        if bytes.contains(&at(a)) || bytes.contains(&at(a.wrapping_add(1))) {
                            out.push((t.table, i));
                            break;
                        }
                    }
                }
            }
        }
        out
    }
}

struct Driver<'a> {
    model: BankModel,
    image: Image<'a>,
    limits: &'a FxMap<Loc, usize>,
    table_log: BTreeSet<crate::report::JumpTable>,
    probes: RefCell<func::Probes>,
    called: FxSet<Loc>,
    steps: usize,
    entries: BTreeMap<Loc, Origin>,
    roots: BTreeMap<Loc, State>,
    results: FxMap<Loc, (Outcome, Option<Outcome>)>,
    inline_bodies: FxMap<Loc, FxMap<Loc, FxMap<Loc, u8>>>,
    summaries: FxMap<Loc, Summary>,
    cells: FxMap<u16, CellInfo>,
    shadows: FxSet<u16>,
    known: FxSet<Loc>,
    dependents: FxMap<Loc, BTreeSet<Loc>>,
    cell_dependents: FxMap<u16, BTreeSet<Loc>>,
    dirty: Vec<Loc>,
    queued: FxSet<Loc>,
}

fn merge_val(a: Val, b: Val) -> Val {
    if a == b { a } else { Val::Top }
}

fn merge_bv(a: Bv, b: Bv) -> Bv {
    if a == b { a } else { Bv::Unknown }
}

/// The join of two summaries of one function, so that a summary only
/// moves up and the fixpoint ends.
fn join(a: &Summary, b: &Summary) -> Summary {
    let empty = |s: &Summary| s.exits.is_empty() || s.assumed;
    let (ra, rb) = match (empty(a), empty(b)) {
        (true, false) => (b, b),
        (false, true) => (a, a),
        _ => (a, b),
    };
    Summary {
        regs: std::array::from_fn(|i| merge_val(ra.regs[i], rb.regs[i])),
        lo: merge_bv(ra.lo, rb.lo),
        hi: merge_bv(ra.hi, rb.hi),
        cart_selector: merge_bv(ra.cart_selector, rb.cart_selector),
        exits: a.exits.union(&b.exits).copied().collect(),
        ctx: a.ctx || b.ctx,
        touches: a.touches || b.touches,
        bank_reg: a.bank_reg.or(b.bank_reg),
        target_regs: a.target_regs.or(b.target_regs),
        pure: a.pure && b.pure,
        store_only: a.store_only && b.store_only,
        relative: a.relative && b.relative,
        enumerated: a.enumerated && b.enumerated,
        assumed: a.assumed && b.assumed,
    }
}

/// Whether every exit value that depends on the entry is an entry register,
/// a byte loaded from memory, or both halves of an entry register pair plus
/// a constant.
fn relative(regs: &[Val; 7]) -> bool {
    use crate::state::{B, Base, C, D, E, H, L};
    let pair = |s: crate::state::Sym| matches!(s.base, Base::Pair(..)) && s.step == 0;
    for (h, l) in [(B, C), (D, E), (H, L)] {
        for (r, other) in [(h, l), (l, h)] {
            let ok = match regs[r] {
                Val::Hi(s) if r == h => pair(s) && regs[other] == Val::Lo(s),
                Val::Lo(s) if r == l => pair(s) && regs[other] == Val::Hi(s),
                v => !v.depends_on_entry() || matches!(v, Val::Entry(_) | Val::At(_)),
            };
            if !ok {
                return false;
            }
        }
    }
    let a = regs[crate::state::A];
    !a.depends_on_entry() || matches!(a, Val::Entry(_) | Val::At(_))
}

fn summarize(o: &Outcome) -> Summary {
    let mut exits = BTreeSet::new();
    let mut regs: Option<[Val; 7]> = None;
    let mut lo: Option<Bv> = None;
    let mut hi: Option<Bv> = None;
    let mut cart_selector: Option<Bv> = None;
    for (k, s) in &o.exits {
        exits.insert(*k);
        regs = Some(match regs {
            None => s.regs,
            Some(r) => std::array::from_fn(|i| merge_val(r[i], s.regs[i])),
        });
        lo = Some(lo.map_or(s.lo, |l| merge_bv(l, s.lo)));
        hi = Some(hi.map_or(s.hi, |h| merge_bv(h, s.hi)));
        cart_selector =
            Some(cart_selector.map_or(s.cart_selector, |b| merge_bv(b, s.cart_selector)));
    }
    let assumed = exits.is_empty()
        && (o.waits || (!o.popped_ret && !(o.unresolved.is_empty() && o.ram.is_empty())));
    if assumed {
        exits.insert(0);
    }
    let assumed = assumed || (exits.is_empty() && o.popped_ret);
    let regs = regs
        .unwrap_or([Val::Top; 7])
        .map(|v| if v == Val::Dep { Val::Top } else { v });
    let kept = if o.touches { Bv::Unknown } else { Bv::Entry };
    let lo = lo.unwrap_or(kept);
    let hi = hi.unwrap_or(kept);
    let cart_selector = cart_selector.unwrap_or(kept);
    let exit_dep = regs
        .iter()
        .any(|v| v.depends_on_entry() && !matches!(v, Val::Entry(_)))
        || lo == Bv::Param
        || hi == Bv::Param
        || cart_selector == Bv::Param;
    Summary {
        exits,
        regs,
        lo,
        hi,
        cart_selector,
        ctx: o.entry_dep || o.computed_dep || o.store_dep || exit_dep || !o.escapes.is_empty(),
        touches: o.touches,
        bank_reg: o.bank_reg,
        target_regs: o.target_regs,
        pure: !o.impure && o.ram.is_empty() && o.unresolved.is_empty(),
        assumed,
        store_only: !(o.entry_dep || o.computed_dep || exit_dep || !o.escapes.is_empty()),
        enumerated: o.enumerated,
        relative: !(o.entry_dep || o.computed_dep || !o.escapes.is_empty()) && relative(&regs),
    }
}

impl Driver<'_> {
    fn add_entry(&mut self, loc: Loc, origin: Origin) {
        if let std::collections::btree_map::Entry::Vacant(v) = self.entries.entry(loc) {
            v.insert(origin);
            self.mark(loc);
        }
    }

    fn mark(&mut self, loc: Loc) {
        if self.queued.insert(loc) {
            self.dirty.push(loc);
        }
    }

    fn seed(&mut self, rom: &[u8], seen: &[Loc]) {
        let mut start = State::symbolic();
        let reset = State::reset(&self.model);
        start.regs = [Val::Top; 7];
        start.lo = reset.lo;
        start.hi = reset.hi;
        start.cart_selector = reset.cart_selector;
        start.irq = reset.irq;
        start.irq_mask = reset.irq_mask;
        let entry = if let crate::state::WindowBank::Known(bank) =
            start.window_bank(&self.model, 0x100)
            && self.model.uses_shared_mapping()
        {
            Loc { bank, addr: 0x100 }
        } else {
            Loc::fixed(0x100)
        };
        self.roots.insert(entry, start);
        self.add_entry(entry, Origin::Root);
        for v in VECTORS {
            let site = Loc {
                bank: entry.bank,
                addr: v,
            };
            let used = self
                .image
                .fetch(site)
                .and_then(|bytes| bytes.first())
                .is_some_and(|b| {
                    *b != 0xFF && !relift_cpu_sm83::BASE[usize::from(*b)].is_illegal()
                });
            if used {
                let mut s = State::symbolic();
                s.regs = [Val::Top; 7];
                s.lo = Bv::Unknown;
                s.hi = Bv::Unknown;
                self.roots.insert(site, s);
                self.add_entry(site, Origin::Root);
            }
        }
        let banks = rom.len().div_ceil(self.image.map.bank_bytes());
        for &l in seen {
            let inside = if l.is_window() {
                usize::from(l.bank) < banks
            } else {
                l.addr < 0x4000
                    && (l.bank == 0
                        || self.model.uses_shared_mapping() && usize::from(l.bank) < banks
                        || self.model.mbc1_lower()
                            && (1..=3).any(|hi| self.model.lower_bank(hi) == Some(l.bank)))
            };
            if !inside || self.roots.contains_key(&l) {
                continue;
            }
            let mut s = State::symbolic();
            s.regs = [Val::Top; 7];
            s.lo = Bv::Unknown;
            s.hi = Bv::Unknown;
            self.roots.insert(l, s);
            self.add_entry(l, Origin::Seen);
        }
    }

    fn process(&mut self, e: Loc) {
        let env = Env {
            model: &self.model,
            image: &self.image,
            summaries: &self.summaries,
            cells: &self.cells,
            shadows: &self.shadows,
            known: &self.known,
            limits: self.limits,
            cache: RefCell::new(FxMap::default()),
            probes: &self.probes,
            budget: RefCell::new(STEP_BUDGET),
            inline_body: RefCell::new(FxMap::default()),
            transfers: RefCell::new(FxMap::default()),
        };
        let alone = if self.roots.contains_key(&e) && !self.called.contains(&e) {
            Outcome::default()
        } else {
            func::run_alone(&env, e, State::symbolic())
        };
        let root = self.roots.get(&e).map(|s| func::run_alone(&env, e, *s));
        self.steps += STEP_BUDGET - *env.budget.borrow();
        let inline_body = env.inline_body.take();
        drop(env);
        let mut sum = summarize(&alone);
        if let Some(old) = self.summaries.get(&e) {
            sum = join(old, &sum);
        }
        if self.summaries.get(&e) != Some(&sum) {
            self.summaries.insert(e, sum);
            let deps: Vec<Loc> = self
                .dependents
                .get(&e)
                .map(|d| d.iter().copied().collect())
                .unwrap_or_default();
            for d in deps {
                self.mark(d);
            }
        }
        for o in std::iter::once(&alone).chain(root.iter()) {
            for d in &o.deps {
                self.dependents.entry(*d).or_default().insert(e);
            }
            for c in &o.cell_deps {
                self.cell_dependents.entry(*c).or_default().insert(e);
            }
            self.known.extend(o.body.keys().copied());
        }
        for o in std::iter::once(&alone).chain(root.iter()) {
            self.table_log.extend(o.tables.iter().copied());
        }
        let mut new_calls = Vec::new();
        let mut irq_vectors = BTreeSet::new();
        let mut changed_cells = Vec::new();
        for o in std::iter::once(&alone).chain(root.iter()) {
            irq_vectors.extend(o.irq_vectors.iter().copied());
            for c in &o.calls {
                new_calls.push((c.target, Origin::Call(c.kind)));
            }
            for x in &o.shadows {
                if self.shadows.insert(*x) {
                    changed_cells.push(*x);
                }
            }
            for s in &o.stores {
                match s {
                    Store::Word { addr, elem, .. } => {
                        if self
                            .cells
                            .entry(*addr)
                            .or_default()
                            .elems
                            .insert(elem.clone())
                        {
                            changed_cells.push(*addr);
                        }
                    }
                    Store::Byte { addr, .. } => {
                        let c = self.cells.entry(*addr).or_default();
                        if !c.loose {
                            c.loose = true;
                            changed_cells.push(*addr);
                            changed_cells.push(addr.wrapping_sub(1));
                        }
                    }
                }
            }
        }
        for vector in irq_vectors {
            if let std::collections::btree_map::Entry::Vacant(e) = self.roots.entry(vector) {
                let mut st = State::symbolic();
                st.irq = Some(0);
                e.insert(st);
                self.add_entry(vector, Origin::Root);
            }
        }
        for (t, o) in new_calls {
            if self.roots.contains_key(&t) && self.called.insert(t) {
                self.mark(t);
            }
            self.add_entry(t, o);
        }
        for c in changed_cells {
            let deps: Vec<Loc> = self
                .cell_dependents
                .get(&c)
                .map(|d| d.iter().copied().collect())
                .unwrap_or_default();
            for d in deps {
                self.mark(d);
            }
        }
        self.results.insert(e, (alone, root));
        self.inline_bodies.insert(e, inline_body);
    }

    /// The banks whose window code may run, before the report.
    fn lift_banks(&self) -> BTreeSet<u16> {
        let mut out: BTreeSet<u16> = self
            .known
            .iter()
            .filter(|l| l.is_window())
            .map(|l| l.bank)
            .collect();
        for (alone, root) in self.results.values() {
            for o in std::iter::once(alone).chain(root.iter()) {
                out.extend(o.blind.iter().copied());
            }
        }
        out
    }

    /// Bank selects that no path reached, in the banks whose every
    /// decodable address is lifted: a constant loaded into A and stored
    /// to a bank register, or a call to a routine that switches banks for
    /// its caller. Each becomes a root, so the code it maps and calls is
    /// found and its bank lifted, until no new bank appears.
    fn switch_roots(&mut self) {
        let mut todo: Vec<(u16, u16)> = vec![(0, 0)];
        let mut done: BTreeSet<u16> = BTreeSet::new();
        while !todo.is_empty() {
            let reached: FxSet<Loc> = self
                .inline_bodies
                .values()
                .flat_map(|m| m.values())
                .flat_map(|b| b.keys().copied())
                .collect();
            let mut found = Vec::new();
            for (bank, start) in todo.drain(..) {
                for addr in start..start + 0x4000 {
                    let loc = Loc { bank, addr };
                    if self.known.contains(&loc)
                        || reached.contains(&loc)
                        || self.roots.contains_key(&loc)
                    {
                        continue;
                    }
                    if self.selects_bank(loc) {
                        found.push(loc);
                    }
                }
            }
            for l in found {
                let mut s = State::symbolic();
                s.regs = [Val::Top; 7];
                s.lo = Bv::Unknown;
                s.hi = Bv::Unknown;
                self.roots.insert(l, s);
                self.add_entry(l, Origin::BankSwitch);
            }
            self.solve();
            for b in self.lift_banks() {
                if done.insert(b) {
                    todo.push((b, 0x4000));
                }
            }
        }
    }

    fn selects_bank(&self, loc: Loc) -> bool {
        let Some(b) = self.image.fetch(loc) else {
            return false;
        };
        match b {
            [0x3E, _, 0xEA, lo, hi, ..] => self
                .model
                .classify(u16::from_le_bytes([*lo, *hi]))
                .is_some(),
            [0xCD, lo, hi, ..] => {
                let addr = u16::from_le_bytes([*lo, *hi]);
                addr < 0x4000
                    && self
                        .summaries
                        .get(&Loc::fixed(addr))
                        .is_some_and(|s| s.touches && s.ctx)
            }
            _ => false,
        }
    }

    fn solve(&mut self) {
        let mut rounds = 0;
        while let Some(e) = self.dirty.pop() {
            self.queued.remove(&e);
            rounds += 1;
            if rounds > MAX_PROCESS {
                break;
            }
            self.process(e);
        }
    }

    fn report(self, rom: &[u8], mapper: &'static str, banks: usize) -> Report {
        let bank_bytes = self.image.map.bank_bytes();
        let offset = |l: Loc| {
            self.image
                .map
                .offset(usize::from(l.bank), l.addr)
                .unwrap_or(usize::MAX)
        };
        let mut covered = vec![false; banks * bank_bytes];
        let mut functions = BTreeMap::new();
        let mut edges = Vec::new();
        let mut unresolved = BTreeSet::new();
        let mut dynamic_writes = BTreeSet::new();
        let lift_banks = self.lift_banks();
        let mut copies: Vec<(Loc, CopyLoop)> = Vec::new();
        let mut ram_sites = Vec::new();
        let mut taken = BTreeSet::new();
        let mut tables = BTreeSet::new();
        let mut ram_pointers = BTreeSet::new();
        let mut inlined: FxSet<Loc> = FxSet::default();
        let mut called: FxSet<Loc> = FxSet::default();
        for (alone, root) in self.results.values() {
            for o in std::iter::once(alone).chain(root.iter()) {
                inlined.extend(o.inlined.iter().copied());
                called.extend(o.calls.iter().map(|c| c.target));
            }
        }
        let mut reach: FxSet<Loc> = self
            .roots
            .keys()
            .filter(|l| self.entries.get(l) != Some(&Origin::BankSwitch))
            .copied()
            .collect();
        let mut stack: Vec<Loc> = reach.iter().copied().collect();
        while let Some(l) = stack.pop() {
            let Some((alone, root)) = self.results.get(&l) else {
                continue;
            };
            for o in std::iter::once(alone).chain(root.iter()) {
                for c in &o.calls {
                    if reach.insert(c.target) {
                        stack.push(c.target);
                    }
                }
            }
        }
        let mut extra: FxMap<Loc, BTreeMap<Loc, u8>> = FxMap::default();
        for (e, m) in &self.inline_bodies {
            if reach.contains(e) {
                for (f, b) in m {
                    extra
                        .entry(*f)
                        .or_default()
                        .extend(b.iter().map(|(l, n)| (*l, *n)));
                }
            }
        }
        for (loc, origin) in &self.entries {
            if !reach.contains(loc) {
                continue;
            }
            let Some((alone, root)) = self.results.get(loc) else {
                continue;
            };
            let mut body = alone.body.clone();
            if let Some(r) = root {
                body.extend(r.body.iter().map(|(l, n)| (*l, *n)));
            }
            if let Some(b) = extra.get(loc) {
                body.extend(b.iter().map(|(l, n)| (*l, *n)));
            }
            let mut own = Vec::new();
            for (l, len) in &body {
                let base = offset(*l);
                for b in base..base + usize::from(*len) {
                    if let Some(c) = covered.get_mut(b) {
                        *c = true;
                    }
                    own.push(b);
                }
            }
            own.sort_unstable();
            own.dedup();
            let sum = self.summaries.get(loc);
            let trampoline = sum.filter(|s| s.ctx).and_then(|s| {
                (s.bank_reg.is_some() || s.target_regs.is_some()).then(|| Trampoline {
                    bank_reg: s.bank_reg.map(reg_name),
                    target_regs: s.target_regs.map(|(h, l)| (reg_name(h), reg_name(l))),
                })
            });
            functions.insert(
                *loc,
                Function {
                    entry: *loc,
                    origin: *origin,
                    body,
                    bytes: own.len(),
                    switches_bank: sum.is_some_and(|s| s.touches),
                    trampoline,
                },
            );
            let rst = loc.addr < 0x40;
            let root_only = root.is_some() && !called.contains(loc) && !rst;
            let mut pick = |o: &Outcome, all: bool| {
                for (u, dep) in &o.unresolved {
                    if all || *dep == Dep::No || !(inlined.contains(loc) || rst) {
                        let u: Unresolved = u.clone();
                        unresolved.insert(u);
                    }
                }
            };
            match root {
                Some(r) if root_only => pick(r, true),
                _ => pick(alone, false),
            }
            for o in std::iter::once(alone).chain(root.iter()) {
                for c in &o.calls {
                    edges.push(Edge {
                        from: c.site,
                        to: c.target,
                        kind: c.kind,
                    });
                }
                dynamic_writes.extend(o.dyn_writes.iter().copied());
                for c in &o.copies {
                    copies.push((*loc, c.clone()));
                }
                taken.extend(o.taken.iter().copied());
                for t in &o.ram {
                    ram_sites.push((*loc, *t));
                }
                tables.extend(o.tables.iter().copied());
                ram_pointers.extend(o.cells.iter().copied());
            }
        }
        let unresolved: Vec<Unresolved> = {
            let mut seen = FxSet::default();
            unresolved
                .into_iter()
                .filter(|u| u.kind != UnresolvedKind::DynamicBankWrite)
                .filter(|u| seen.insert((u.at, u.kind)))
                .collect()
        };
        edges.sort();
        edges.dedup();
        let mut coverage: BTreeMap<u16, BankCoverage> = BTreeMap::new();
        for b in 0..banks {
            let bank = u16::try_from(b).unwrap_or(u16::MAX);
            let n = covered[b * bank_bytes..(b + 1) * bank_bytes]
                .iter()
                .filter(|c| **c)
                .count();
            coverage.insert(
                bank,
                BankCoverage {
                    functions: 0,
                    bytes: n,
                },
            );
        }
        for loc in functions.keys() {
            if let Some(c) = coverage.get_mut(&loc.bank) {
                c.functions += 1;
            }
        }
        ram_sites.sort();
        ram_sites.dedup();
        copies.sort_by_key(|(l, c)| (*l, c.at));
        copies.dedup();
        let ram_code: Vec<RamCode> = ram_sites
            .into_iter()
            .map(|(function, transfer)| {
                let copied_by = copies
                    .iter()
                    .filter(|(_, c)| {
                        let len = c
                            .counts
                            .iter()
                            .max()
                            .map_or(0x100, |n| if *n == 0 { 0x100 } else { u16::from(*n) });
                        c.dests.iter().any(|d| {
                            transfer.target >= *d
                                && u32::from(transfer.target) < u32::from(*d) + u32::from(len)
                        })
                    })
                    .cloned()
                    .collect();
                RamCode {
                    transfer,
                    function,
                    copied_by,
                }
            })
            .collect();
        let known: FxSet<Loc> = functions
            .values()
            .flat_map(|f| f.body.keys().copied())
            .collect();
        let unreached_pointers = taken
            .into_iter()
            .filter(|t| t.target.is_none_or(|l| !known.contains(&l)))
            .collect();
        let roots: Vec<Loc> = functions.keys().copied().collect();
        let mut targets: Vec<u16> = ram_code.iter().map(|c| c.transfer.target).collect();
        targets.extend(window_ram_targets(rom, &lift_banks));
        targets.sort_unstable();
        targets.dedup();
        let code: FxSet<Loc> = functions
            .values()
            .flat_map(|f| f.body.keys().copied())
            .collect();
        let mut ram_ops =
            crate::ramcode::predict(rom, &self.model, &roots, &code, &lift_banks, &targets);
        ram_ops.live.extend(stop_forms(rom, &code));
        let edge = edge_forms(rom, &code, &ram_ops.ops);
        ram_ops.live.extend(edge);
        ram_ops.live.sort_unstable();
        ram_ops.live.dedup();
        Report {
            unreached_pointers,
            mapper,
            banks,
            remapped_lower: self.model.remapped_lower(),
            functions,
            edges,
            coverage,
            unresolved,
            dynamic_writes: dynamic_writes.into_iter().collect(),
            ram_code,
            tables: tables.into_iter().collect(),
            ram_pointers: ram_pointers.into_iter().collect(),
            ram_ops,
            lift_banks,
        }
    }
}

/// The RAM addresses that a direct jump or call at any address of the fixed
/// window (past its header) or of a lifted bank goes to: the build lifts every decodable
/// address there, whether or not discovery reached it, so the code such a
/// transfer runs from RAM is predicted too.
fn window_ram_targets(rom: &[u8], banks: &BTreeSet<u16>) -> Vec<u16> {
    let mut out = BTreeSet::new();
    let mut scan = |base: usize, bytes: usize| {
        let Some(win) = rom.get(base..(base + bytes).min(rom.len())) else {
            return;
        };
        for (i, w) in win.windows(3).enumerate() {
            if base == 0 && (0x100..0x150).contains(&i) {
                continue;
            }
            if matches!(
                w[0],
                0xC3 | 0xCD | 0xC2 | 0xCA | 0xD2 | 0xDA | 0xC4 | 0xCC | 0xD4 | 0xDC
            ) {
                let t = u16::from_le_bytes([w[1], w[2]]);
                if t >= 0xC000 {
                    out.insert(t);
                }
            }
        }
    };
    scan(0, ROM_BANK_SIZE);
    let bytes = RomMap::for_rom(rom).bank_bytes();
    for &b in banks.iter().filter(|&&b| b > 0) {
        scan(usize::from(b) * bytes, bytes);
    }
    out.into_iter().collect()
}

/// The HALT-bug forms at `$8000` after a `HALT` or `STOP` in `code` at a
/// window's last address, as live forms (an opcode plus 0x100) of each
/// opcode `ops` predicts at `$8000`: the RAM table, where the HALT bug
/// after a `HALT` in RAM finds its form, starts at `$8000`.
fn edge_forms(rom: &[u8], code: &FxSet<Loc>, ops: &[crate::RamOp]) -> Vec<(u16, u16, u16)> {
    let keys: Vec<u16> = ops
        .iter()
        .filter(|o| o.addr == 0x8000 && o.key < 0x100 && o.key != 0xCB)
        .map(|o| 0x100 | o.key)
        .collect();
    let mut out = Vec::new();
    for l in code.iter().filter(|l| l.addr == 0x7FFF) {
        let at = RomMap::for_rom(rom).offset(usize::from(l.bank), l.addr);
        if at
            .and_then(|o| rom.get(o))
            .is_some_and(|&b| b == 0x76 || b == 0x10)
        {
            out.extend(keys.iter().map(|&k| (l.bank, 0x8000, k)));
        }
    }
    out
}

/// The live ROM forms after the `STOP` instructions in `code`: a `STOP`
/// that switches the CGB's speed may leave its second byte on the bus as
/// the opcode fetched at the address after it, so that byte runs there
/// with the operands that follow, read from after it or, when the fetch
/// did not move the program counter, from it.
fn stop_forms(rom: &[u8], code: &FxSet<Loc>) -> Vec<(u16, u16, u16)> {
    let byte = |bank: u16, addr: u16| {
        RomMap::for_rom(rom)
            .offset(usize::from(bank), addr)
            .and_then(|o| rom.get(o).copied())
    };
    let mut out = Vec::new();
    for l in code {
        if byte(l.bank, l.addr) != Some(0x10) {
            continue;
        }
        let at = l.addr.wrapping_add(2);
        if (at < 0x4000) != (l.addr < 0x4000) || at >= 0x8000 {
            continue;
        }
        if let (Some(op), Some(own)) = (byte(l.bank, l.addr.wrapping_add(1)), byte(l.bank, at))
            && op != own
            && op != 0xCB
        {
            out.push((l.bank, at, u16::from(op)));
            out.push((l.bank, at, 0x100 | u16::from(op)));
        }
    }
    out
}
