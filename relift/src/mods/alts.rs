//! The build side of bundled mods: which functions of a module they patch,
//! each lifted once with every mod's code as alternative instructions that
//! the function chooses between at run time, and the C `mods.c` holds
//! (`relift/mods.h`).
//!
//! At each guest address some mods write, the instruction run is the one
//! the mods on make there: each byte comes from the last mod on, in
//! declared order, that writes it. A choice tree over the mods covering the
//! address picks it ([`relift_emit::Choice`]); each distinct word is lifted
//! once. The function's extent is everything any of its instructions
//! reaches, so it holds the code of every combination, and its jump tables
//! are read under every combination of its mods (of those near its computed
//! jumps, past [`MAX_TABLE_MODS`] mods).

use std::collections::{BTreeMap, BTreeSet};
use std::path::{Path, PathBuf};
use std::sync::Arc;

use relift_analyze::{Analysis, EntryKind, Insn};
use relift_guest::{Frontend, Module};
use relift_ir::{Flow, Next};

use super::bundled::{self, Bundled, ModImage, Swap, SwapC};
use super::hooks::Kind;
use crate::import::BoxError;

/// The bundled mods' part of one module of the build.
#[derive(Clone, Debug, Default)]
pub struct ModulePlan {
    /// Each mod alone applied to the module, when it patches it.
    pub per_mod: Vec<Option<ModImage>>,
    /// The functions mods patch or hook.
    pub swaps: Vec<Swap>,
    /// Each mod's hooks in the module.
    pub hooks: Vec<Vec<PlannedHook>>,
    pub(crate) cold: Cold,
}

/// A hook of a bundled mod's source, placed in one module.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct PlannedHook {
    /// Where it runs.
    pub kind: Kind,
    /// The guest address of its instruction or function.
    pub addr: u64,
    /// The C function.
    pub symbol: String,
    /// The entries of the functions it is in.
    pub fns: Vec<u64>,
    /// `file:line`, for messages.
    pub at: String,
}

/// The entries of `a` each mod's writes touch, by entry.
pub fn touched_by_mods(
    a: &Analysis,
    granule: u64,
    base: u64,
    per_mod: &[Option<ModImage>],
) -> BTreeMap<u64, Vec<usize>> {
    let mut out: BTreeMap<u64, Vec<usize>> = BTreeMap::new();
    for (k, m) in per_mod.iter().enumerate() {
        let Some(m) = m else { continue };
        let guest: Vec<_> = m
            .ranges
            .iter()
            .map(|r| base + r.start..base + r.end)
            .collect();
        for e in super::conflicts::touched(a, granule, &guest) {
            out.entry(e).or_default().push(k);
        }
    }
    out
}

/// The name of the lifted function that holds a patched function with its
/// alternatives; the main unit calls it and dispatch enters it.
pub fn switch_name(module: usize, entry: u64) -> String {
    format!("rl_modsw_{module}_{entry:x}")
}

/// What one module's patched functions need from the build.
pub struct Variants<'a> {
    /// The CPU.
    pub fe: &'a (dyn Frontend + Sync),
    /// The module index.
    pub index: usize,
    /// The module with the user mods applied.
    pub module: &'a Module,
    /// The entries of its functions, by kind.
    pub known: &'a BTreeMap<u64, EntryKind>,
    /// The host name of each function of the main emit, and of each
    /// patched one, by entry.
    pub names: &'a BTreeMap<u64, String>,
    /// The runtime's overrides, by entry.
    pub overrides: &'a [relift_emit::Override],
    /// The bundled mods.
    pub list: &'a [Bundled],
    /// The module's plan.
    pub plan: &'a ModulePlan,
}

/// The choice between the words at one address, over mod indices.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Tree {
    /// The word.
    Word(Vec<u8>),
    /// `on` while the mod is on, else `off`.
    If(usize, Box<Tree>, Box<Tree>),
}

impl Tree {
    fn words(&self, out: &mut Vec<Vec<u8>>) {
        match self {
            Tree::Word(w) => {
                if !out.contains(w) {
                    out.push(w.clone());
                }
            }
            Tree::If(_, a, b) => {
                a.words(out);
                b.words(out);
            }
        }
    }

    fn mods(&self, out: &mut BTreeSet<usize>) {
        if let Tree::If(m, a, b) = self {
            out.insert(*m);
            a.mods(out);
            b.mods(out);
        }
    }

    /// The word while the mods in `on` are on.
    pub fn pick(&self, on: &dyn Fn(usize) -> bool) -> &[u8] {
        match self {
            Tree::Word(w) => w,
            Tree::If(m, a, b) => {
                if on(*m) {
                    a.pick(on)
                } else {
                    b.pick(on)
                }
            }
        }
    }
}

/// The mods' writes into one module image, for the choice at an address.
pub struct Writes<'a> {
    /// The image the mods write over.
    pub image: &'a [u8],
    /// Its guest address.
    pub base: u64,
    /// Each mod alone applied.
    pub per_mod: &'a [Option<ModImage>],
    /// The bundled mods.
    pub list: &'a [Bundled],
}

impl Writes<'_> {
    /// The mods whose writes cover a byte of `[pc, pc + len)`, in declared
    /// order, each with the bits of the bytes it covers.
    fn covering(&self, pc: u64, len: u64) -> Vec<(usize, u64)> {
        let Some(off) = pc.checked_sub(self.base) else {
            return Vec::new();
        };
        let mut out = Vec::new();
        for (k, m) in self.per_mod.iter().enumerate() {
            let Some(m) = m else { continue };
            let mut bits = 0u64;
            for r in &m.ranges {
                for b in r.start.max(off)..r.end.min(off + len) {
                    bits |= 1 << (b - off);
                }
            }
            if bits != 0 {
                out.push((k, bits));
            }
        }
        out
    }

    /// The choice tree of the `len` bytes at `pc`.
    pub fn tree(&self, pc: u64, len: u64) -> Option<Tree> {
        let cover = self.covering(pc, len);
        if cover.is_empty() {
            return None;
        }
        let off = usize::try_from(pc - self.base).ok()?;
        let n = usize::try_from(len).ok()?;
        let orig = self.image.get(off..off + n)?;
        Some(self.node(off, orig, &cover, vec![None; n], &[]))
    }

    fn node(
        &self,
        off: usize,
        orig: &[u8],
        cover: &[(usize, u64)],
        fixed: Vec<Option<u8>>,
        on: &[usize],
    ) -> Tree {
        let free: u64 = fixed
            .iter()
            .enumerate()
            .filter(|(_, b)| b.is_none())
            .map(|(i, _)| 1u64 << i)
            .sum();
        for (x, &(k, bits)) in cover.iter().enumerate().rev() {
            if bits & free == 0 || on.iter().any(|&o| bundled::exclusive(self.list, o, k)) {
                continue;
            }
            let img = &self.per_mod[k].as_ref().expect("covering mod").image;
            let mut with = fixed.clone();
            for (i, b) in with.iter_mut().enumerate() {
                if (bits & free) >> i & 1 != 0 {
                    *b = Some(img[off + i]);
                }
            }
            let mut on2 = on.to_vec();
            on2.push(k);
            let rest = &cover[..x];
            return Tree::If(
                k,
                Box::new(self.node(off, orig, rest, with, &on2)),
                Box::new(self.node(off, orig, rest, fixed, on)),
            );
        }
        Tree::Word(
            fixed
                .iter()
                .zip(orig)
                .map(|(f, o)| f.unwrap_or(*o))
                .collect(),
        )
    }
}

/// One patched function with its alternatives, before emission.
#[derive(Debug, Default)]
pub struct Merged {
    /// The instructions by key ([`relift_emit::alt_key`]), each with its
    /// raw word.
    pub insts: BTreeMap<u64, (Insn, u64)>,
    /// The choice at each address with alternatives, over keys, with the
    /// mods as switches.
    pub at: BTreeMap<u64, relift_emit::Choice>,
    /// The mod of each switch, ascending.
    pub mods: Vec<usize>,
    /// Jump table targets by the computed jump's address.
    pub tables: BTreeMap<u64, Vec<u64>>,
    /// The landing pads in the function.
    pub pads: BTreeSet<u64>,
    /// The addresses only alternatives reach.
    pub extra: BTreeSet<u64>,
    /// The computed jumps whose tables differ between combinations of the
    /// mods that write near them.
    pub mixed_tables: usize,
    /// The function as the game's bytes make it, alone.
    pub base: Option<relift_analyze::Function>,
}

/// The instructions back from a computed jump whose bytes its table's
/// reading may depend on (the jump table search's reach, rounded up).
const TABLE_WINDOW: u64 = 160;

/// The most mods whose combinations a function's jump tables are read
/// under: all the function's mods when it has at most this many, else those
/// writing near its computed jumps.
const MAX_TABLE_MODS: usize = 12;

fn raw(word: &[u8]) -> u64 {
    word.iter()
        .rev()
        .fold(0u64, |v, &b| (v << 8) | u64::from(b))
}

fn lift(fe: &dyn Frontend, m: &Module, pc: u64, word: &[u8]) -> Insn {
    let mut bytes = word.to_vec();
    let g = word.len() as u64;
    if let Some(rest) = m.bytes_at(pc + g) {
        bytes.extend_from_slice(&rest[..rest.len().min(16)]);
    }
    match fe.lift(&bytes, pc) {
        Ok(mut b) => {
            b.insts.shrink_to_fit();
            Insn::Lifted(Arc::new(b))
        }
        Err(e) => Insn::Failed(e),
    }
}

/// The function at `entry` of `m`, discovered with `known` as boundaries;
/// an error when it calls code that is no function yet.
fn discover(
    fe: &(dyn Frontend + Sync),
    m: &Module,
    known: &BTreeMap<u64, EntryKind>,
    entry: u64,
) -> Result<Option<relift_analyze::Function>, BoxError> {
    let mut skip = known.clone();
    skip.remove(&entry);
    let mut va = relift_analyze::discover_more(fe, m, &skip, &[entry]);
    if let Some(extra) = va.functions.keys().find(|&&e| e != entry) {
        return Err(format!(
            "a bundled mod makes {entry:#x} reach new code at {extra:#x}; mods that add functions cannot be bundled yet"
        )
        .into());
    }
    Ok(va.functions.remove(&entry))
}

/// The function at `entry` with every mod's code ([`Merged`]).
///
/// # Errors
///
/// A mod makes the function call or reach code that is no function of the
/// analysis yet, or the function has computed jumps, more than
/// [`MAX_TABLE_MODS`] mods, and more than that many near its computed
/// jumps.
pub fn merge(
    fe: &(dyn Frontend + Sync),
    module: &Module,
    known: &BTreeMap<u64, EntryKind>,
    w: &Writes<'_>,
    entry: u64,
) -> Result<Merged, BoxError> {
    let g = fe.granule();
    let entries: BTreeSet<u64> = known.keys().copied().collect();
    let orig = discover(fe, module, known, entry)?
        .ok_or_else(|| format!("no function lifts at {entry:#x}"))?;
    let mut out = Merged {
        tables: orig.tables.clone(),
        pads: orig.pads.clone(),
        ..Merged::default()
    };
    let mut trees: BTreeMap<u64, Tree> = BTreeMap::new();
    let mut words: BTreeMap<u64, Vec<(Vec<u8>, Insn)>> = BTreeMap::new();
    let mut work: Vec<u64> = orig.insts.keys().copied().collect();
    work.push(entry);
    let mut scratch: Option<Module> = None;
    let mut read: BTreeSet<Vec<usize>> = BTreeSet::new();
    let mut tabs: BTreeMap<u64, BTreeSet<Vec<u64>>> = BTreeMap::new();
    loop {
        while let Some(pc) = work.pop() {
            if words.contains_key(&pc) || !module.is_code(pc) {
                continue;
            }
            let base = module
                .bytes_at(pc)
                .map(|b| b[..b.len().min(g as usize)].to_vec())
                .unwrap_or_default();
            let mut ws = vec![base.clone()];
            if let Some(t) = w.tree(pc, g) {
                t.words(&mut ws);
                trees.insert(pc, t);
            }
            let mut lifted = Vec::new();
            for word in ws {
                let i = if word == base {
                    orig.insts
                        .get(&pc)
                        .cloned()
                        .unwrap_or_else(|| lift(fe, module, pc, &word))
                } else {
                    lift(fe, module, pc, &word)
                };
                if let Insn::Lifted(b) = &i
                    && let (Flow::Call { .. }, Next::Const(t)) = (b.exit.flow, b.exit.next)
                    && !known.contains_key(&t)
                    && t != entry
                {
                    return Err(format!(
                            "a bundled mod makes {entry:#x} call new code at {t:#x}; mods that add functions cannot be bundled yet"
                        )
                        .into());
                }
                work.extend(relift_analyze::successors(module, &entries, entry, &i));
                lifted.push((word, i));
            }
            words.insert(pc, lifted);
        }
        for p in &module.pads {
            if words.contains_key(&p.site)
                && !entries.contains(&p.addr)
                && module.is_code(p.addr)
                && out.pads.insert(p.addr)
            {
                work.push(p.addr);
            }
        }
        for t in out.tables.values().flatten() {
            if !words.contains_key(t) && (*t == entry || !entries.contains(t)) {
                work.push(*t);
            }
        }
        let jumps: Vec<u64> = words
            .iter()
            .filter(|(_, ws)| {
                ws.iter().any(|(_, i)| {
                    matches!(i, Insn::Lifted(b) if b.exit.flow == Flow::Jump && matches!(b.exit.next, Next::Dynamic(_)))
                })
            })
            .map(|(&pc, _)| pc)
            .collect();
        let mut fmods = BTreeSet::new();
        for t in trees.values() {
            t.mods(&mut fmods);
        }
        let cand: Vec<usize> = if fmods.len() <= MAX_TABLE_MODS {
            fmods.iter().copied().collect()
        } else {
            let mut near = BTreeSet::new();
            for &j in &jumps {
                let lo = j.saturating_sub(TABLE_WINDOW * g);
                near.extend(fmods.iter().copied().filter(|&k| {
                    w.per_mod[k].as_ref().is_some_and(|m| {
                        m.ranges
                            .iter()
                            .any(|r| w.base + r.start < j + g && w.base + r.end > lo)
                    })
                }));
            }
            near.into_iter().collect()
        };
        if !jumps.is_empty() && !cand.is_empty() && read.insert(cand.clone()) {
            if cand.len() > MAX_TABLE_MODS {
                return Err(format!(
                    "{} bundled mods write near the computed jumps of the function at {entry:#x}; at most {MAX_TABLE_MODS} may",
                    cand.len()
                )
                .into());
            }
            let rest: Vec<usize> = fmods
                .iter()
                .copied()
                .filter(|k| !cand.contains(k))
                .collect();
            for mask in 0..1usize << cand.len() {
                let on: Vec<usize> = cand
                    .iter()
                    .enumerate()
                    .filter(|(x, _)| mask >> x & 1 != 0)
                    .map(|(_, &k)| k)
                    .collect();
                if on.iter().enumerate().any(|(x, &a)| {
                    on[x + 1..]
                        .iter()
                        .any(|&b| bundled::exclusive(w.list, a, b))
                }) {
                    continue;
                }
                let tries: &[bool] = if rest.is_empty() {
                    &[false]
                } else {
                    &[false, true]
                };
                for &outside in tries {
                    let mut all = on.clone();
                    if outside {
                        for &k in &rest {
                            if !all.iter().any(|&o| bundled::exclusive(w.list, o, k)) {
                                all.push(k);
                            }
                        }
                    }
                    all.sort_unstable();
                    let m = scratch.get_or_insert_with(|| module.clone());
                    m.image = bundled::combine(&module.image, w.per_mod, &all);
                    let Some(f) = discover(fe, m, known, entry)? else {
                        continue;
                    };
                    for (pc, t) in &f.tables {
                        let have = out.tables.entry(*pc).or_default();
                        for x in t {
                            if !have.contains(x) {
                                have.push(*x);
                            }
                        }
                        have.sort_unstable();
                    }
                    for (&pc, i) in &f.insts {
                        if matches!(i, Insn::Lifted(b) if b.exit.flow == Flow::Jump && matches!(b.exit.next, Next::Dynamic(_)))
                        {
                            tabs.entry(pc)
                                .or_default()
                                .insert(f.tables.get(&pc).cloned().unwrap_or_default());
                        }
                    }
                    out.pads.extend(f.pads.iter().copied());
                    work.extend(f.insts.keys().copied());
                }
            }
        }
        for t in out.tables.values().flatten() {
            if !words.contains_key(t) && (*t == entry || !entries.contains(t)) {
                work.push(*t);
            }
        }
        work.retain(|pc| !words.contains_key(pc));
        if work.is_empty() {
            break;
        }
    }
    out.mixed_tables = tabs.values().filter(|t| t.len() > 1).count();
    let mut mods = BTreeSet::new();
    for t in trees.values() {
        t.mods(&mut mods);
    }
    out.mods = mods.into_iter().collect();
    for (&pc, ws) in &words {
        out.add_words(pc, ws, trees.get(&pc));
        if !orig.insts.contains_key(&pc) {
            out.extra.insert(pc);
        }
    }
    out.tables
        .retain(|pc, t| words.contains_key(pc) && !t.is_empty());
    out.pads.retain(|p| words.contains_key(p));
    out.base = Some(orig);
    Ok(out)
}

impl Merged {
    fn add_words(&mut self, pc: u64, ws: &[(Vec<u8>, Insn)], tree: Option<&Tree>) {
        let mut keys = Vec::new();
        for (n, (word, i)) in ws.iter().enumerate() {
            let key = if n == 0 {
                pc
            } else {
                relift_emit::alt_key(pc, n as u64)
            };
            self.insts.insert(key, (i.clone(), raw(word)));
            keys.push((word.clone(), key));
        }
        if let Some(t) = tree {
            let c = choice(t, &keys, &self.mods);
            if c != relift_emit::Choice::Key(pc) {
                self.at.insert(pc, c);
            }
        }
    }

    fn alternatives(&self) -> relift_emit::Alternatives {
        let (prologue, cond) = prologue(&self.mods);
        relift_emit::Alternatives {
            at: self.at.clone(),
            prologue,
            cond,
            extra: self.extra.clone(),
        }
    }
}

fn emit_insn((i, raw): &(Insn, u64)) -> relift_emit::Insn<'_> {
    match i {
        Insn::Lifted(block) => relift_emit::Insn::Lifted { block, raw: *raw },
        Insn::Failed(e) => relift_emit::Insn::Failed(e),
    }
}

#[derive(Clone, Debug, Default)]
pub(crate) struct Cold {
    pub hooks: BTreeMap<u64, Vec<relift_emit::Hook>>,
    pub alternatives: BTreeMap<u64, relift_emit::Alternatives>,
    words: BTreeMap<u64, BTreeMap<u64, (Insn, u64)>>,
}

impl Cold {
    pub fn apply<'a>(&'a self, f: &mut relift_emit::Function<'a>) {
        if let Some(words) = self.words.get(&f.entry) {
            f.insts
                .extend(words.iter().map(|(&key, i)| (key, emit_insn(i))));
        }
    }
}

impl ModulePlan {
    pub(crate) fn cold_copy(
        &self,
        fe: &dyn Frontend,
        module: &Module,
        analysis: &Analysis,
        list: &[Bundled],
    ) -> Result<Cold, BoxError> {
        let writes = Writes {
            image: &module.image,
            base: module.base,
            per_mod: &self.per_mod,
            list,
        };
        let mut cold = Cold::default();
        for s in &self.swaps {
            let mut m = Merged {
                mods: s.mods.clone(),
                ..Merged::default()
            };
            for (&pc, i) in &analysis.functions[&s.entry].insts {
                if !s.mods.is_empty()
                    && let Some(tree) = writes.tree(pc, fe.granule())
                {
                    let mut ws = vec![tree.pick(&|_| false).to_vec()];
                    tree.words(&mut ws);
                    let words: Vec<_> = ws
                        .into_iter()
                        .map(|w| {
                            let insn = lift(fe, module, pc, &w);
                            (w, insn)
                        })
                        .collect();
                    m.add_words(pc, &words, Some(&tree));
                } else {
                    m.insts.insert(pc, (i.clone(), 0));
                }
            }
            for (key, hooks) in hooks_of(self, list, s, &m)? {
                let placed = cold.hooks.entry(key).or_default();
                for hook in hooks {
                    if !placed.contains(&hook) {
                        placed.push(hook);
                    }
                }
            }
            if !m.at.is_empty() {
                cold.alternatives.insert(s.entry, m.alternatives());
                cold.words
                    .insert(s.entry, m.insts.split_off(&relift_emit::ALT_KEY));
            }
        }
        Ok(cold)
    }
}

fn choice(t: &Tree, keys: &[(Vec<u8>, u64)], mods: &[usize]) -> relift_emit::Choice {
    match t {
        Tree::Word(w) => relift_emit::Choice::Key(
            keys.iter()
                .find(|(x, _)| x == w)
                .map(|(_, k)| *k)
                .expect("lifted word"),
        ),
        Tree::If(m, a, b) => {
            let (on, off) = (choice(a, keys, mods), choice(b, keys, mods));
            if on == off {
                return on;
            }
            relift_emit::Choice::If {
                switch: mods.binary_search(m).expect("switch"),
                on: Box::new(on),
                off: Box::new(off),
            }
        }
    }
}

/// The C that takes the switches of `mods` at a function's start.
fn prologue(mods: &[usize]) -> (String, Vec<String>) {
    if mods.is_empty() {
        return (String::new(), Vec::new());
    }
    let mut t = String::from("    const uint64_t *rl_mw = rl_mods_words();\n");
    let mut cond = Vec::new();
    for (i, &k) in mods.iter().enumerate() {
        t.push_str(&format!(
            "    const int rl_sw{i} = rl_mw && (rl_mw[{}] >> {} & 1u);\n",
            k / 64,
            k % 64
        ));
        cond.push(format!("rl_sw{i}"));
    }
    (t, cond)
}

/// The hooks of the mods in `mods` in the function `m` at `entry`, by
/// instruction key.
fn hooks_of(
    plan: &ModulePlan,
    list: &[Bundled],
    swap: &Swap,
    m: &Merged,
) -> Result<BTreeMap<u64, Vec<relift_emit::Hook>>, BoxError> {
    let mut out: BTreeMap<u64, Vec<relift_emit::Hook>> = BTreeMap::new();
    let keys_at = |pc: u64| -> Vec<u64> {
        m.insts
            .keys()
            .copied()
            .filter(|&k| relift_emit::key_pc(k) == pc)
            .collect()
    };
    let entry = swap.entry;
    let mut mods: Vec<_> = swap.mods.iter().chain(&swap.hooked).copied().collect();
    mods.sort_unstable();
    for k in mods {
        for h in plan.hooks.get(k).into_iter().flatten() {
            let (keys, may_return): (Vec<u64>, bool) = match h.kind {
                Kind::At if m.insts.contains_key(&h.addr) => (keys_at(h.addr), false),
                Kind::At if h.fns.contains(&entry) => {
                    return Err(format!(
                        "mods.bundled {}: {}: with the mods' patches, {:#x} is no longer an instruction of the function at {entry:#x}",
                        list[k].name, h.at, h.addr
                    )
                    .into());
                }
                Kind::Entry if h.addr == entry => (keys_at(entry), true),
                Kind::Return if h.addr == entry => (
                    m.insts
                        .iter()
                        .filter(|(_, (i, _))| {
                            matches!(i, Insn::Lifted(b) if b.exit.flow == Flow::Return)
                        })
                        .map(|(&k, _)| k)
                        .collect(),
                    false,
                ),
                _ => continue,
            };
            for key in keys {
                out.entry(key).or_default().push(relift_emit::Hook {
                    name: h.symbol.clone(),
                    may_return,
                });
            }
        }
    }
    Ok(out)
}

/// The constant targets of the instructions of `m` that leave it.
fn targets(m: &Merged) -> BTreeSet<u64> {
    let mut out = BTreeSet::new();
    for (i, _) in m.insts.values() {
        let Insn::Lifted(b) = i else { continue };
        match b.exit.next {
            Next::Const(t) => {
                out.insert(t);
            }
            Next::Select {
                taken, not_taken, ..
            } => {
                out.insert(taken);
                out.insert(not_taken);
            }
            Next::Dynamic(_) => {}
        }
        if let Flow::Call { ret } = b.exit.flow {
            out.insert(ret);
        }
    }
    out.retain(|t| !m.insts.contains_key(t));
    out
}

/// Lifts and emits every patched function of the module, with its
/// alternatives, into `dir`; returns the C files and the functions for
/// `mods.c`.
///
/// # Errors
///
/// As [`merge`], or a hook's instruction is gone.
pub fn emit(v: &Variants<'_>, dir: &Path) -> Result<(Vec<PathBuf>, Vec<SwapC>), BoxError> {
    let mut files = Vec::new();
    let mut out = Vec::new();
    let w = Writes {
        image: &v.module.image,
        base: v.module.base,
        per_mod: &v.plan.per_mod,
        list: v.list,
    };
    for s in &v.plan.swaps {
        let m = merge(v.fe, v.module, v.known, &w, s.entry)?;
        let insts: BTreeMap<u64, relift_emit::Insn<'_>> =
            m.insts.iter().map(|(&k, i)| (k, emit_insn(i))).collect();
        let last = m
            .insts
            .iter()
            .filter(|(k, _)| **k & relift_emit::ALT_KEY == 0)
            .map(|(&pc, (i, _))| match i {
                Insn::Lifted(b) => pc + u64::from(b.len),
                Insn::Failed(_) => pc + v.fe.granule(),
            })
            .max()
            .unwrap_or(s.entry);
        let host = v.names[&s.entry].clone();
        let fns = [relift_emit::Function {
            entry: s.entry,
            name: host.clone(),
            guest_name: None,
            span: last.saturating_sub(s.entry),
            insts,
            tables: m.tables.clone(),
            pads: m.pads.clone(),
            guesses: BTreeMap::new(),
            entries: BTreeMap::new(),
        }];
        let hooks = hooks_of(v.plan, v.list, s, &m)?;
        let mut ovs: Vec<relift_emit::Override> = Vec::new();
        for t in targets(&m) {
            if let Some(o) = v.overrides.iter().find(|o| o.entry == t) {
                if o.entry != s.entry {
                    ovs.push(o.clone());
                }
            } else if let Some(n) = v.names.get(&t) {
                ovs.push(relift_emit::Override {
                    entry: t,
                    host_fn: n.clone(),
                    may_unwind: true,
                    resume_point: false,
                    declare: true,
                    lifted_code: true,
                });
            }
        }
        let mut alternatives = BTreeMap::new();
        if !m.at.is_empty() {
            alternatives.insert(s.entry, m.alternatives());
        }
        let d = dir.join(format!("{:x}", s.entry));
        let mut write = |emitted: relift_emit::Output, d: &Path| -> Result<(), BoxError> {
            std::fs::create_dir_all(d)?;
            for file in &emitted.files {
                let path = d.join(&file.name);
                relift_cache::write_if_changed(&path, file.text.as_bytes())?;
                if file.name.ends_with(".c") {
                    files.push(path);
                }
            }
            Ok(())
        };
        let opts = |sym: String, alternatives, decl: String| relift_emit::Options {
            unit_name: format!("{}+mods", v.module.name),
            unit_symbol: sym,
            module_base: v.module.base,
            write_marks: relift_switch::WRITE_MARKS,
            regs_in_context: !hooks.is_empty(),
            piece_bytes: usize::MAX,
            hooks: hooks.clone(),
            alternatives,
            guess_decl: decl,
            ..relift_emit::Options::default()
        };
        let mut decl = String::new();
        if let (Some(a), Some(base)) = (alternatives.get_mut(&s.entry), &m.base) {
            let off = format!("{host}_off");
            let fns = [relift_emit::Function {
                entry: s.entry,
                name: off.clone(),
                guest_name: None,
                span: base.span(v.fe.granule()),
                insts: base
                    .insts
                    .iter()
                    .map(|(&pc, i)| {
                        let e = match i {
                            Insn::Lifted(b) => relift_emit::Insn::Lifted {
                                block: b,
                                raw: raw(v
                                    .module
                                    .bytes_at(pc)
                                    .map_or(&[][..], |b| &b[..b.len().min(4)])),
                            },
                            Insn::Failed(e) => relift_emit::Insn::Failed(e),
                        };
                        (pc, e)
                    })
                    .collect(),
                tables: base.tables.clone(),
                pads: base.pads.clone(),
                guesses: BTreeMap::new(),
                entries: BTreeMap::new(),
            }];
            let sym = format!("rl_modunit_{}_{:x}_off", v.index, s.entry);
            write(
                relift_emit::emit(v.fe, &fns, &ovs, &opts(sym, BTreeMap::new(), String::new())),
                &d.join("off"),
            )?;
            let any: Vec<&str> = a.cond.iter().map(String::as_str).collect();
            a.prologue.push_str(&format!(
                "    if (!({}))\n        RL_MUSTTAIL return {off}(c, mem);\n",
                any.join(" | ")
            ));
            decl = format!("RL_LIFTED({off});\n");
        }
        let sym = format!("rl_modunit_{}_{:x}", v.index, s.entry);
        write(
            relift_emit::emit(v.fe, &fns, &ovs, &opts(sym, alternatives, decl)),
            &d,
        )?;
        out.push(SwapC {
            entry: s.entry,
            switch: host,
            mods: m.mods.clone(),
            mixed_tables: m.mixed_tables,
        });
    }
    Ok((files, out))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn b(name: &str, exclusive: &[&str]) -> Bundled {
        Bundled {
            ui: relift_info::SettingUi::default(),
            name: name.into(),
            label: name.into(),
            description: String::new(),
            default: false,
            requires: Vec::new(),
            exclusive: exclusive.iter().map(|s| s.to_string()).collect(),
            after: Vec::new(),
            patches: Vec::new(),
            source: None,
            helpers: Vec::new(),
            hash: String::new(),
            live: false,
            extra_memory_mib: relift_switch::program::ModMemory::Fixed(0),
            hidden: false,
        }
    }

    fn img(base: &[u8], at: usize, bytes: &[u8]) -> Option<ModImage> {
        let mut image = base.to_vec();
        image[at..at + bytes.len()].copy_from_slice(bytes);
        Some(ModImage {
            ranges: std::iter::once(at as u64..(at + bytes.len()) as u64).collect(),
            image,
        })
    }

    #[test]
    fn the_word_at_an_address_is_the_last_mod_ons_per_byte() {
        let base = vec![0u8; 8];
        let per_mod = vec![
            img(&base, 0, &[1, 1, 1, 1]),
            img(&base, 2, &[2, 2]),
            img(&base, 0, &[3, 3, 3, 3]),
        ];
        let list = [b("a", &[]), b("b", &[]), b("c", &["a"])];
        let w = Writes {
            image: &base,
            base: 0x1000,
            per_mod: &per_mod,
            list: &list,
        };
        let t = w.tree(0x1000, 4).expect("covered");
        for mask in 0..8u32 {
            let on = |k: usize| mask >> k & 1 != 0;
            if on(0) && on(2) {
                continue;
            }
            let want = bundled::combine(
                &base,
                &per_mod,
                &(0..3).filter(|&k| on(k)).collect::<Vec<_>>(),
            );
            assert_eq!(t.pick(&on), &want[..4], "mask {mask}");
        }
        let mut ws = Vec::new();
        t.words(&mut ws);
        assert_eq!(ws.len(), 5, "{ws:?}");
        assert!(w.tree(0x1004, 4).is_none());
    }

    #[test]
    fn sixteen_mods_on_one_word_give_seventeen_words_not_a_power_of_two() {
        let base = vec![0u8; 4];
        let per_mod: Vec<_> = (0..16u8).map(|k| img(&base, 0, &[k + 1; 4])).collect();
        let list: Vec<Bundled> = (0..16).map(|k| b(&format!("m{k}"), &[])).collect();
        let w = Writes {
            image: &base,
            base: 0,
            per_mod: &per_mod,
            list: &list,
        };
        let t = w.tree(0, 4).expect("covered");
        let mut ws = Vec::new();
        t.words(&mut ws);
        assert_eq!(ws.len(), 17);
        for mask in [0u32, 1, 0x8000, 0xffff, 0x0f0f, 0x1234] {
            let on = |k: usize| mask >> k & 1 != 0;
            let want = bundled::combine(
                &base,
                &per_mod,
                &(0..16).filter(|&k| on(k)).collect::<Vec<_>>(),
            );
            assert_eq!(t.pick(&on), &want[..4], "mask {mask:#x}");
        }
    }
}
