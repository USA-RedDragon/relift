//! The driver: roots, the fixed point over function runs and the report.

use std::cell::RefCell;
use std::collections::{BTreeMap, BTreeSet, HashMap, HashSet};
use std::rc::Rc;
use std::sync::Arc;

use crate::config::Config;
use crate::eval;
use crate::func::{self, Env, FnRun, Lifted, Summary};
use crate::image::Image;
use crate::loc::Loc;
use crate::platform::Platform;
use crate::report::{CopyKind, Function, Limit, Origin, RamCopy, Report, UnresolvedKind};
use relift_cpu_arm32::regs::{self, Mode};
use relift_ir::Op;

use crate::val::{self, Abs, State};

/// Discovery rounds before the table stops are taken as they are.
const MAX_ROUNDS: usize = 8;
/// Function runs per function before the fixed point gives up.
const MAX_RUNS_PER_FUNCTION: usize = 1024;
/// The most bytes all table copies of a run hold together: tables of
/// code a writer copies to RAM ([`CopyKind::Table`]) past it are dropped
/// and the report says so ([`Limit::TableCopies`]).
const MAX_TABLE_BYTES: u32 = 1 << 20;
/// The most constants one RAM word is followed with ([`Limit::WordValues`]):
/// a word stored a value computed from its own (a counter, a cursor) holds
/// a new constant after every run of its writer, and each one runs its
/// readers again.
const MAX_WORD_VALUES: usize = 64;
/// The most bytes all rewrites of a run hold together: stores into code
/// in RAM past it make no rewrite ([`CopyKind::Rewrite`]) and the report
/// says so ([`Limit::Rewrites`]).
const MAX_REWRITE_BYTES: u32 = 1 << 22;
/// How many calls down [`Driver::next_queued`] follows queued callees.
const MAX_CALLEE_HOPS: usize = 64;

/// Finds the functions of the code on `platform` reachable from the
/// roots of `config`, and from its seeds: entries when they open a stack
/// frame, else candidates checked as code addresses taken are.
#[must_use]
pub fn discover(platform: &dyn Platform, config: &Config) -> Report {
    let mut image = Image::new(platform, config.options);
    image.copies.clone_from(&config.loads);
    let mut roots = config.roots.clone();
    for &l in &config.seeds {
        if roots.contains(&l) {
            continue;
        }
        if func::opens_frame(&image, l) {
            roots.push(l);
        } else if l.copy.is_none() {
            image.seeds.push(l);
        }
    }
    run(image, &roots, &config.hints)
}

/// Whether the instruction at `l` only goes on to the next one.
fn falls_through(env: &Env<'_>, l: Loc) -> bool {
    let Some(w) = env.image.fetch(l) else {
        return false;
    };
    env.lift_uncached(l, w)
        .is_ok_and(|lifted| func::falls_through(&lifted.1, l))
}

/// A code address candidate: the address, the state, the RAM copy that
/// holds it, whether only the scan of every image word gives it, and
/// whether that word is in another segment than the address.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
struct Cand {
    addr: u32,
    thumb: bool,
    copy: Option<u16>,
    scanned: bool,
    far: bool,
}

impl Cand {
    fn taken(addr: u32, thumb: bool) -> Cand {
        Cand {
            addr,
            thumb,
            copy: None,
            scanned: false,
            far: false,
        }
    }

    fn loc(self) -> Loc {
        Loc {
            addr: self.addr,
            thumb: self.thumb,
            copy: self.copy,
        }
    }
}

/// The field stores of one run that keep the same bits: the first store,
/// the bits kept and each store's address and source word.
type FieldGroup = (Loc, u32, Vec<(u32, u32)>);

/// Runs discovery to its fixed point with the table stops known so far.
/// An image table runs at most to the next stop, and the stops (the bases
/// of other tables taken as constants, function entries) are only known
/// once the code is: when one found falls inside a table that was read
/// past it, the discovery starts again with it known, until no table is
/// read past a stop.
fn run(mut image: Image<'_>, roots: &[Loc], hints: &[Loc]) -> Report {
    let mut stops = BTreeSet::new();
    let mut cache = RefCell::new(HashMap::new());
    let mut conc = RefCell::new(HashMap::new());
    for _ in 0..MAX_ROUNDS {
        let mut d = Driver::new(image.clone(), stops, cache, conc);
        for &r in roots {
            d.add_root(r, Origin::Entry);
        }
        for &h in hints {
            d.add_root(h, Origin::Hint);
        }
        d.settle();
        let found = d.found_stops();
        let cut = d
            .runs
            .values()
            .flat_map(|r| r.tab_reads.iter())
            .chain(d.scans.iter())
            .any(|&(base, end)| {
                found
                    .range(base.saturating_add(1)..end)
                    .any(|s| !d.stops.contains(s))
            });
        if !cut {
            return d.report();
        }
        stops = std::mem::take(&mut d.stops);
        stops.extend(found);
        image.written = std::mem::take(&mut d.image.written);
        cache = std::mem::take(&mut d.cache);
        conc = std::mem::take(&mut d.conc);
    }
    let mut d = Driver::new(image, stops, cache, conc);
    for &r in roots {
        d.add_root(r, Origin::Entry);
    }
    for &h in hints {
        d.add_root(h, Origin::Hint);
    }
    d.settle();
    d.report()
}

/// Facts that changed: the summaries of these functions, the constants
/// stored at these RAM words, these image bytes becoming variables, and
/// new copies (destination and length).
#[derive(Default)]
struct Changes {
    summaries: HashSet<Loc>,
    words: HashSet<u32>,
    bytes: HashSet<u32>,
    copies: Vec<(u32, u32)>,
}

impl Changes {
    /// Whether a run that used `d` may find more now.
    fn touch(&self, d: &func::Deps) -> bool {
        d.callees.iter().any(|l| self.summaries.contains(l))
            || d.reads.iter().any(|a| self.words.contains(a))
            || d.data
                .iter()
                .any(|&(a, n)| (0..u32::from(n)).any(|i| self.bytes.contains(&a.wrapping_add(i))))
            || !self.copies.is_empty()
                && (d.ram_no_copy
                    || d.ram.iter().any(|&a| {
                        self.copies
                            .iter()
                            .any(|&(dst, len)| a.wrapping_sub(dst) < len)
                    }))
    }
}

struct Driver<'a> {
    image: Image<'a>,
    roots: BTreeMap<Loc, Origin>,
    origins: HashMap<Loc, Origin>,
    arm_copies: RefCell<HashMap<u16, bool>>,
    entries: HashSet<Loc>,
    runs: HashMap<Loc, FnRun>,
    run_count: HashMap<Loc, usize>,
    summaries: HashMap<Loc, Summary>,
    ptrs: HashMap<u32, BTreeSet<u32>>,
    /// RAM words code also stores values to that are not constant.
    open: HashSet<u32>,
    /// RAM words copied to other RAM words: source to destinations.
    moves: HashMap<u32, BTreeSet<u32>>,
    specials: RefCell<func::Specials>,
    boots: RefCell<func::Boots>,
    callers: HashMap<Loc, BTreeSet<Loc>>,
    /// The mode, masks, SPSRs and banked registers at each call site of a
    /// function, by function and site.
    site_psr: HashMap<Loc, BTreeMap<Loc, crate::val::Psr>>,
    /// Their join: what a function reached only through discovered edges
    /// starts with.
    entry_psr: HashMap<Loc, crate::val::Psr>,
    readers: HashMap<u32, BTreeSet<Loc>>,
    irq: BTreeSet<u32>,
    queue: BTreeSet<Loc>,
    cache: RefCell<HashMap<(Loc, u32), Lifted>>,
    conc: RefCell<crate::func::Runs>,
    no_tables: BTreeSet<Loc>,
    rejected: BTreeSet<Loc>,
    /// Instructions from which every run reaches a dead end of a rejected
    /// candidate.
    doomed: HashSet<Loc>,
    /// Runs of instructions that only go on to the next one too long for
    /// a candidate ([`func::Probe::straight`]).
    straight_runs: RefCell<BTreeMap<(bool, u32), u32>>,
    /// The bytes of all table copies so far ([`MAX_TABLE_BYTES`]).
    table_bytes: u32,
    /// The bytes of all rewrites so far ([`MAX_REWRITE_BYTES`]).
    rewrite_bytes: u32,
    /// The bounds the run reached.
    limits: BTreeSet<Limit>,
    /// The facts changed since the runs on callers' constants were last
    /// brought up to date.
    changes: Changes,
    stops: BTreeSet<u32>,
    /// The address-taken tables found: base and the address after the last
    /// word read.
    scans: Vec<(u32, u32)>,
}

impl<'a> Driver<'a> {
    fn new(
        image: Image<'a>,
        stops: BTreeSet<u32>,
        cache: RefCell<HashMap<(Loc, u32), Lifted>>,
        conc: RefCell<crate::func::Runs>,
    ) -> Driver<'a> {
        Driver {
            image,
            roots: BTreeMap::new(),
            origins: HashMap::new(),
            arm_copies: RefCell::new(HashMap::new()),
            entries: HashSet::new(),
            runs: HashMap::new(),
            run_count: HashMap::new(),
            summaries: HashMap::new(),
            ptrs: HashMap::new(),
            open: HashSet::new(),
            moves: HashMap::new(),
            specials: RefCell::new(HashMap::new()),
            boots: RefCell::new(HashMap::new()),
            callers: HashMap::new(),
            site_psr: HashMap::new(),
            entry_psr: HashMap::new(),
            readers: HashMap::new(),
            irq: BTreeSet::new(),
            queue: BTreeSet::new(),
            cache,
            conc,
            no_tables: BTreeSet::new(),
            rejected: BTreeSet::new(),
            doomed: HashSet::new(),
            straight_runs: RefCell::new(BTreeMap::new()),
            table_bytes: 0,
            rewrite_bytes: 0,
            limits: BTreeSet::new(),
            changes: Changes::default(),
            stops,
            scans: Vec::new(),
        }
    }

    /// The table stops the discovered code gives: the ROM addresses it
    /// both reads as a constant word and reads a table at (a base that is
    /// an offset into another table is no stop), and the ROM function
    /// entries.
    fn found_stops(&self) -> BTreeSet<u32> {
        let refs: HashSet<u32> = self
            .runs
            .values()
            .flat_map(|r| r.refs.iter().copied())
            .collect();
        let mut s: BTreeSet<u32> = self
            .runs
            .values()
            .flat_map(|r| r.tab_reads.iter().map(|t| t.0))
            .filter(|b| refs.contains(b))
            .chain(self.scans.iter().map(|t| t.0))
            .collect();
        s.extend(
            self.entries
                .iter()
                .filter(|l| l.copy.is_none())
                .map(|l| l.addr),
        );
        s
    }

    fn add_root(&mut self, l: Loc, o: Origin) {
        self.roots.entry(l).or_insert(o);
        self.add_entry(l, o);
    }

    fn add_entry(&mut self, l: Loc, o: Origin) {
        self.origins.entry(l).or_insert(o);
        if self.entries.insert(l) {
            self.queue.insert(l);
            for (g, r) in &self.runs {
                if *g != l && r.body.contains_key(&l) {
                    self.queue.insert(*g);
                }
            }
        }
    }

    fn resolve_irq(&mut self) {
        let mut addrs: Vec<_> = self.irq.iter().map(|&v| (v, v & 1 != 0)).collect();
        if let Some((e, m)) = self.image.platform.irq_entry() {
            self.mirror_vectors(e, m);
            addrs.push((e, false));
        }
        for (v, thumb) in addrs {
            let addr = if thumb { v & !1 } else { v & !3 };
            if let Ok(ls) = func::locs(&self.image, Loc::rom(addr, thumb), addr, thumb) {
                for l in ls {
                    self.add_root(l, Origin::Irq);
                }
            }
        }
    }

    /// The code addresses discovered code takes: odd words in the image
    /// or in a RAM copy (as the copy's own code reads them) that
    /// discovered code reads as constants (Thumb functions, in the image or
    /// in the copies that hold them), and the
    /// tables of such words a constant read points at; with
    /// [`crate::Options::arm_pointers`] the even words it reads too (ARM
    /// functions), and with [`crate::Options::scan_words`] every word of
    /// the image. A candidate becomes an entry when its own run lifts
    /// without an undefined instruction, stays in code bytes and overlaps
    /// no constant read as data and no instruction found in the other
    /// state or at another alignment.
    fn address_taken(&mut self) -> bool {
        let opts = self.image.options;
        let platform = self.image.platform;
        let mut data: HashSet<u32> = HashSet::new();
        let mut words: BTreeSet<u32> = BTreeSet::new();
        for r in self.runs.values() {
            for &(a, n) in &r.data {
                for i in 0..u32::from(n) {
                    data.insert(a.wrapping_add(i));
                }
                if n == 4 {
                    words.insert(a);
                }
            }
        }
        let mut code: HashMap<u32, (u32, bool)> = HashMap::new();
        let mut ram_code: HashMap<u32, Vec<(u16, u32, bool)>> = HashMap::new();
        for r in self.runs.values() {
            for (l, n) in &r.body {
                for i in 0..u32::from(*n) {
                    let a = l.addr.wrapping_add(i);
                    match l.copy {
                        None => {
                            code.insert(a, (l.addr, l.thumb));
                        }
                        Some(c) => {
                            let at = ram_code.entry(a).or_default();
                            if !at.contains(&(c, l.addr, l.thumb)) {
                                at.push((c, l.addr, l.thumb));
                            }
                        }
                    }
                }
            }
        }
        let mut cands: BTreeSet<Cand> = BTreeSet::new();
        for r in self.runs.values() {
            cands.extend(r.escaped.iter().map(|&v| Cand::taken(v & !1, true)));
        }
        cands.extend(
            self.image
                .seeds
                .iter()
                .map(|l| Cand::taken(l.addr, l.thumb)),
        );
        let word = |a: u32| self.image.read(None, a, 4);
        let mut scans = Vec::new();
        for &a in &words {
            for (c, v) in self.copy_words(a) {
                for (t, thumb) in [(v & !1, v & 1 == 1), (v, false)] {
                    if !(thumb || opts.arm_pointers && v & 3 == 0) {
                        continue;
                    }
                    if platform.code_addr(t) {
                        cands.insert(Cand::taken(t, thumb));
                    } else {
                        cands.extend(self.copy_cands(Some(c), t, thumb));
                    }
                }
            }
            let Some(v) = word(a) else { continue };
            if v & 1 == 1 && !platform.code_addr(v & !1) {
                cands.extend(self.copy_cands(None, v & !1, true));
            }
            if opts.arm_pointers && v & 3 == 0 && !platform.code_addr(v) {
                cands.extend(self.copy_cands(None, v, false));
            }
            if v & 1 == 1 && platform.code_addr(v & !1) {
                cands.insert(Cand::taken(v & !1, true));
            }
            if opts.arm_pointers && v & 3 == 0 && platform.code_addr(v) {
                cands.insert(Cand::taken(v, false));
            }
            if v & 3 == 0 && self.image.in_image(v) {
                let mut t = v;
                while let Some(e) = word(t) {
                    if !(e & 1 == 1 && platform.code_addr(e & !1))
                        || data.contains(&t) && !words.contains(&t)
                        || t > v && self.stops.range(v + 1..=t + 3).next().is_some()
                    {
                        break;
                    }
                    cands.insert(Cand::taken(e & !1, true));
                    t += 4;
                }
                if t > v {
                    scans.push((v, t + 4));
                }
            }
        }
        if opts.scan_words {
            let segments = platform.segments();
            let segment = |a: u32| {
                segments
                    .iter()
                    .rposition(|(b, d)| a.wrapping_sub(*b) < d.len() as u32)
            };
            for &(base, bytes) in &segments {
                for (i, w) in bytes.as_chunks::<4>().0.iter().enumerate() {
                    let a = base + 4 * i as u32;
                    if code.contains_key(&a) && !data.contains(&a) {
                        continue;
                    }
                    let v = u32::from_le_bytes(*w);
                    let (t, thumb) = match v & 3 {
                        1 | 3 => (v & !1, true),
                        0 if opts.arm_pointers => (v, false),
                        _ => continue,
                    };
                    if !platform.code_addr(t) {
                        cands.extend(
                            self.copy_cands(None, t, thumb)
                                .into_iter()
                                .map(|c| Cand { scanned: true, ..c }),
                        );
                        continue;
                    }
                    if cands.contains(&Cand::taken(t, thumb)) {
                        continue;
                    }
                    cands.insert(Cand {
                        addr: t,
                        thumb,
                        copy: None,
                        scanned: true,
                        far: segment(a) != segment(t),
                    });
                }
            }
        }
        self.scans.extend(scans);
        let mut added = false;
        let mut seen: HashSet<Loc> = HashSet::new();
        let callees = RefCell::new(HashMap::new());
        let lifts = RefCell::new(HashMap::new());
        let reached = self.reached();
        for c in cands {
            let l = c.loc();
            if !seen.insert(l) || !platform.owns(c.addr) {
                continue;
            }
            if self.entries.contains(&l) && !reached.contains(&l) && self.runs.contains_key(&l) {
                self.add_root(l, Origin::AddressTaken);
                added = true;
                continue;
            }
            if self.entries.contains(&l)
                || self.rejected.contains(&l)
                || l.copy.is_none() && code.get(&l.addr) == Some(&(l.addr, c.thumb))
                || l.copy.is_some() && self.runs.values().any(|r| r.body.contains_key(&l))
            {
                continue;
            }
            if !c.thumb && !self.always_runs(l) {
                self.rejected.insert(l);
                continue;
            }
            if c.scanned
                && c.thumb
                && l.copy
                    .is_some_and(|k| self.arm_copy(k) || self.arm_around(l))
            {
                self.rejected.insert(l);
                continue;
            }
            if c.far && !func::opens_frame(&self.image, l) {
                continue;
            }
            let run = {
                let env = Env {
                    image: &self.image,
                    summaries: &self.summaries,
                    entries: &self.entries,
                    ptrs: &self.ptrs,
                    open: &self.open,
                    boot: &self.roots,
                    cache: &self.cache,
                    runs: &self.conc,
                    stops: &self.stops,
                    depth: 0,
                    specials: &self.specials,
                    boots: &self.boots,
                };
                let probe = func::Probe {
                    data: &data,
                    code: &code,
                    ram_code: &ram_code,
                    doomed: &self.doomed,
                    callees: &callees,
                    depth: 0,
                    lifts: &lifts,
                    straight: &self.straight_runs,
                };
                func::probe(&env, l, &self.no_tables, &probe)
            };
            if let Some(d) = run.dead_end {
                self.doom(d);
            }
            if run.rejected || c.scanned && c.thumb && self.covers_arm(&run) {
                self.rejected.insert(l);
                continue;
            }
            self.add_root(l, Origin::AddressTaken);
            added = true;
        }
        added
    }

    /// The exception vectors at the platform's IRQ entry `e` that copies
    /// put at its mirror `m`: each copy that holds `m` gets a twin at
    /// `e`, from the copy's bytes at `m - e` on, so the vectors are lifted
    /// where the CPU runs them (a boot stub and the code that replaces it
    /// each give one).
    fn mirror_vectors(&mut self, e: u32, m: u32) {
        let back = m.wrapping_sub(e);
        let mut twins = Vec::new();
        for c in self.image.copies_at(m) {
            let src = &self.image.copies[usize::from(c)];
            let from = back.max(src.dst);
            let bytes = &src.bytes[(from - src.dst) as usize..];
            let dst = from.wrapping_sub(back);
            if !self
                .image
                .copies
                .iter()
                .any(|o| o.dst == dst && *o.bytes == *bytes)
            {
                twins.push(RamCopy {
                    site: src.site,
                    kind: CopyKind::Run,
                    src: Some(from),
                    dst,
                    bytes: Arc::from(bytes),
                });
            }
        }
        for t in twins {
            self.changes.copies.push((t.dst, t.len()));
            self.image.copies.push(t);
        }
    }

    /// The words the copies that hold `a` keep there, as their own code
    /// reads them.
    fn copy_words(&self, a: u32) -> Vec<(u16, u32)> {
        if !self.image.is_ram(a) {
            return Vec::new();
        }
        self.image
            .copies_at(a)
            .into_iter()
            .filter_map(|c| Some((c, self.image.read(Some(c), a, 4)?)))
            .collect()
    }

    /// The candidates for a code address `t` in RAM read from copy `c` or
    /// from the image: in `c` when it holds `t`, else in every copy that
    /// does.
    fn copy_cands(&self, c: Option<u16>, t: u32, thumb: bool) -> Vec<Cand> {
        if !self.image.is_ram(t) {
            return Vec::new();
        }
        let copies = match c {
            Some(c) if self.image.holds(c, t) => vec![c],
            _ => self.image.copies_at(t),
        };
        copies
            .into_iter()
            .map(|c| Cand {
                copy: Some(c),
                ..Cand::taken(t, thumb)
            })
            .collect()
    }

    /// Whether at least four of the five words around `l` in its copy
    /// lift as ARM instructions that run whatever the flags are: ARM code in a copy
    /// that also holds Thumb code, where a halfword a ROM word names is
    /// not the start of Thumb code.
    fn arm_around(&self, l: Loc) -> bool {
        let w = l.addr & !3;
        let n = (0..5u32)
            .filter(|i| {
                w.checked_add(4 * i)
                    .and_then(|a| a.checked_sub(8))
                    .is_some_and(|addr| {
                        self.always_runs(Loc {
                            addr,
                            thumb: false,
                            ..l
                        })
                    })
            })
            .count();
        n >= 4
    }

    /// The functions the roots reach through edges: those a report lists.
    fn reached(&self) -> BTreeSet<Loc> {
        self.reached_skipping(self.roots.keys().copied().collect(), &HashSet::new())
    }

    /// The functions `work` reaches through edges, never entering those in
    /// `skip`.
    fn reached_skipping(&self, mut work: Vec<Loc>, skip: &HashSet<Loc>) -> BTreeSet<Loc> {
        let mut seen: BTreeSet<Loc> = BTreeSet::new();
        while let Some(l) = work.pop() {
            if skip.contains(&l) || !seen.insert(l) {
                continue;
            }
            if let Some(r) = self.runs.get(&l) {
                work.extend(r.edges.iter().map(|e| e.target));
            }
        }
        seen
    }

    fn env(&self) -> Env<'_> {
        Env {
            image: &self.image,
            summaries: &self.summaries,
            entries: &self.entries,
            ptrs: &self.ptrs,
            open: &self.open,
            boot: &self.roots,
            cache: &self.cache,
            runs: &self.conc,
            stops: &self.stops,
            depth: 0,
            specials: &self.specials,
            boots: &self.boots,
        }
    }

    /// Marks `end` and the instructions before it that can only fall
    /// through to the next one as doomed.
    fn doom(&mut self, end: Loc) {
        let env = self.env();
        let mut doomed = vec![end];
        let mut l = end;
        while let Some(addr) = l.addr.checked_sub(l.size()) {
            l = Loc { addr, ..l };
            if self.doomed.contains(&l) || !falls_through(&env, l) {
                break;
            }
            doomed.push(l);
        }
        self.doomed.extend(doomed);
    }

    /// Whether the instruction at `l` runs whatever the flags are, as a
    /// function's first instruction does.
    fn always_runs(&self, l: Loc) -> bool {
        let env = self.env();
        let Some(w) = self.image.fetch(l) else {
            return false;
        };
        let Ok(lifted) = env.lift(l, w) else {
            return false;
        };
        let out = eval::eval(
            &lifted.1,
            l,
            &State::entry(l.thumb),
            &self.image,
            false,
            None,
        );
        out.may_run && !out.may_skip
    }

    /// Whether most words of copy `c` lift as ARM instructions that run
    /// whatever the flags are: ARM code, where a halfword a ROM word names
    /// is not the start of Thumb code. In Thumb code few words are.
    fn arm_copy(&self, c: u16) -> bool {
        if let Some(&v) = self.arm_copies.borrow().get(&c) {
            return v;
        }
        let Some(copy) = self.image.copies.get(usize::from(c)) else {
            return false;
        };
        let (dst, words) = (copy.dst, copy.len() / 4);
        let arm = (0..words)
            .filter(|i| {
                self.always_runs(Loc {
                    addr: dst + 4 * i,
                    thumb: false,
                    copy: Some(c),
                })
            })
            .count();
        let v = words >= 4 && 4 * arm >= 3 * words as usize;
        self.arm_copies.borrow_mut().insert(c, v);
        v
    }

    /// Whether a Thumb run covers ARM code: half or more of its halfwords
    /// at 2 mod 4 (at least four) are the upper half of a word that lifts
    /// as an ARM instruction that runs whatever the flags are. In Thumb
    /// code few halfwords are; in ARM code nearly every word is one.
    fn covers_arm(&self, run: &FnRun) -> bool {
        let tops: Vec<Loc> = run
            .body
            .keys()
            .filter(|b| b.thumb && b.addr % 4 == 2)
            .map(|b| Loc {
                addr: b.addr - 2,
                thumb: false,
                copy: b.copy,
            })
            .collect();
        let arm = tops.iter().filter(|l| self.always_runs(**l)).count();
        tops.len() >= 4 && 2 * arm >= tops.len()
    }

    /// Solves until no address-taken entry and no rewritten instruction is
    /// new.
    fn settle(&mut self) {
        loop {
            self.solve();
            while self.refresh_specials() {
                self.solve();
            }
            if !self.address_taken() && !self.rewritten() {
                break;
            }
        }
    }

    /// The code in RAM that may hold other bytes than the copy it was found
    /// in. Every constant stored to a constant address that changes an
    /// instruction found there in some copy makes a rewrite of that copy
    /// (its bytes with the store) and an entry at the instruction in both,
    /// so code that finds either unit there goes on from it. Rewrites start
    /// from their copy, never from each other: an instruction that finds
    /// another rewrite in place leaves for that one's entry. Where copies
    /// at one address hold different instructions, each copy gets an entry
    /// at the first of each run of them and at those a branch reaches.
    /// A run that stores words which are another word of RAM with one
    /// field set to a value not known ([`val::Base::Field`]) is taken to
    /// set the same value in each, and makes a rewrite for every value the
    /// field can hold.
    fn rewritten(&mut self) -> bool {
        let stores: BTreeSet<(u32, u8, u32, Loc)> = self
            .runs
            .values()
            .flat_map(|r| r.ram_stores.iter().map(|&(s, a, n, v)| (a, n, v, s)))
            .collect();
        let mut code: BTreeMap<u32, BTreeSet<(bool, u16)>> = BTreeMap::new();
        for r in self.runs.values() {
            for l in r.body.keys() {
                if let Some(c) = l.copy
                    && !self.image.is_table(c)
                {
                    code.entry(l.addr)
                        .or_default()
                        .insert((l.thumb, self.image.base(c)));
                }
            }
        }
        let mut roots = Vec::new();
        let targets: HashSet<(u32, bool)> = self
            .runs
            .values()
            .flat_map(|r| r.branches.iter().map(|(_, to)| (to.addr, to.thumb)))
            .collect();
        let units = |at: u32, thumb: bool, ls: &BTreeSet<(bool, u16)>| -> BTreeMap<u16, u32> {
            ls.iter()
                .filter(|l| l.0 == thumb)
                .filter_map(|&(_, b)| {
                    let w = self.image.fetch(Loc {
                        addr: at,
                        thumb,
                        copy: Some(b),
                    })?;
                    Some((b, w))
                })
                .collect()
        };
        let differ = |u: &BTreeMap<u16, u32>| u.values().collect::<BTreeSet<_>>().len() > 1;
        for (&at, ls) in &code {
            for thumb in [false, true] {
                let u = units(at, thumb, ls);
                if !differ(&u) {
                    continue;
                }
                let size = if thumb { 2 } else { 4 };
                let before = code
                    .get(&at.wrapping_sub(size))
                    .map(|p| units(at.wrapping_sub(size), thumb, p))
                    .unwrap_or_default();
                let same_run = differ(&before) && before.keys().eq(u.keys());
                if same_run && !targets.contains(&(at, thumb)) {
                    continue;
                }
                roots.extend(u.keys().map(|&b| Loc {
                    addr: at,
                    thumb,
                    copy: Some(b),
                }));
            }
        }
        for &(a, n, v, site) in &stores {
            for (&at, ls) in code.range(a.saturating_sub(3)..a.saturating_add(u32::from(n))) {
                for &(thumb, b) in ls {
                    let size = if thumb { 2 } else { 4 };
                    if at + size <= a {
                        continue;
                    }
                    let Some(p) = self.rewrite(b, &[(a, n, v)], site) else {
                        continue;
                    };
                    for c in [b, p] {
                        roots.push(Loc {
                            addr: at,
                            thumb,
                            copy: Some(c),
                        });
                    }
                }
            }
        }
        let groups: BTreeSet<FieldGroup> = self
            .runs
            .values()
            .flat_map(|r| {
                let mut by: BTreeMap<u32, (Loc, Vec<(u32, u32)>)> = BTreeMap::new();
                for &(s, a, src, keep) in &r.field_stores {
                    let g = by.entry(keep).or_insert((s, Vec::new()));
                    g.0 = g.0.min(s);
                    g.1.push((a, src));
                }
                by.into_iter().map(|(k, (s, mut v))| {
                    v.sort_unstable();
                    v.dedup();
                    (s, k, v)
                })
            })
            .collect();
        for (site, keep, stores) in &groups {
            let Some((lo, bits)) = val::field(*keep) else {
                continue;
            };
            let hit = |a: u32| -> Vec<(u32, bool, u16)> {
                code.range(a.saturating_sub(3)..a + 4)
                    .flat_map(|(&at, ls)| ls.iter().map(move |&(t, b)| (at, t, b)))
                    .filter(|&(at, t, _)| at + if t { 2 } else { 4 } > a)
                    .collect()
            };
            let bases: BTreeSet<u16> = stores
                .iter()
                .flat_map(|&(a, _)| hit(a))
                .map(|h| h.2)
                .collect();
            for b in bases {
                for v in 0..1u32 << bits {
                    let writes: Vec<(u32, u8, u32)> = stores
                        .iter()
                        .filter_map(|&(a, src)| {
                            let w = self.image.read(Some(b), src, 4)?;
                            Some((a, 4, (w & keep) | (v << lo)))
                        })
                        .collect();
                    let Some(p) = self.rewrite(b, &writes, *site) else {
                        continue;
                    };
                    for &(a, _) in stores {
                        for (at, thumb, hb) in hit(a) {
                            if hb != b {
                                continue;
                            }
                            for c in [b, p] {
                                roots.push(Loc {
                                    addr: at,
                                    thumb,
                                    copy: Some(c),
                                });
                            }
                        }
                    }
                }
            }
        }
        let mut added = false;
        for l in roots {
            if !self.roots.contains_key(&l) {
                self.add_root(l, Origin::Rewritten);
                added = true;
            }
        }
        added
    }

    /// The copy that holds copy `b` with each `(a, n, v)` of `writes`
    /// stored (`v` at `a`, `n` bytes), made when no copy does; `None` when
    /// they change no byte of `b`.
    fn rewrite(&mut self, b: u16, writes: &[(u32, u8, u32)], site: Loc) -> Option<u16> {
        let c = self.image.copies.get(usize::from(b))?;
        let mut bytes = c.bytes.to_vec();
        for &(a, n, v) in writes {
            for i in 0..u32::from(n) {
                let off = a.wrapping_add(i).wrapping_sub(c.dst) as usize;
                if let Some(x) = bytes.get_mut(off) {
                    *x = (v >> (8 * i)) as u8;
                }
            }
        }
        if *bytes == *c.bytes {
            return None;
        }
        let dst = c.dst;
        if let Some(i) = self
            .image
            .copies
            .iter()
            .position(|o| o.dst == dst && *o.bytes == *bytes)
        {
            return u16::try_from(i).ok();
        }
        let len = bytes.len() as u32;
        if self.rewrite_bytes + len > MAX_REWRITE_BYTES {
            self.limits.insert(Limit::Rewrites);
            return None;
        }
        let i = u16::try_from(self.image.copies.len()).ok()?;
        self.rewrite_bytes += len;
        self.image.copies.push(RamCopy {
            site,
            kind: CopyKind::Rewrite(b),
            src: None,
            dst,
            bytes: Arc::from(bytes),
        });
        self.changes.copies.push((dst, len));
        Some(i)
    }

    /// Runs again the runs on callers' constants that used older facts,
    /// until none changes; queues the functions that took the findings of
    /// one that changed. Whether any was queued.
    fn refresh_specials(&mut self) -> bool {
        let changes = std::mem::take(&mut self.changes);
        for s in self.specials.borrow_mut().values_mut() {
            s.stale |= changes.touch(&s.deps);
        }
        let mut changed: HashSet<func::SpecialKey> = HashSet::new();
        loop {
            let stale: Vec<(func::SpecialKey, crate::val::Psr, u8)> = self
                .specials
                .borrow()
                .iter()
                .filter(|(_, s)| s.stale)
                .map(|(k, s)| (*k, s.psr.clone(), s.depth))
                .collect();
            if stale.is_empty() {
                break;
            }
            let mut round: HashSet<func::SpecialKey> = HashSet::new();
            for (k, psr, depth) in stale {
                let (sp, deps) = func::run_special(&self.env(), k, &psr, depth, &self.no_tables);
                let mut map = self.specials.borrow_mut();
                let Some(e) = map.get_mut(&k) else { continue };
                e.stale = false;
                e.deps = deps;
                if *e.special != sp {
                    e.special = Rc::new(sp);
                    round.insert(k);
                }
            }
            if round.is_empty() {
                break;
            }
            for e in self.specials.borrow_mut().values_mut() {
                if e.special.uses.iter().any(|u| round.contains(u)) {
                    e.stale = true;
                }
            }
            changed.extend(round);
        }
        let users: Vec<Loc> = self
            .runs
            .iter()
            .filter(|(_, r)| r.specials_used.iter().any(|k| changed.contains(k)))
            .map(|(l, _)| *l)
            .collect();
        let any = !users.is_empty();
        self.queue.extend(users);
        any
    }

    /// The next function to run: the first queued one, or a queued
    /// function it calls, followed down at most [`MAX_CALLEE_HOPS`]
    /// calls, so that callees settle before their callers run again.
    fn next_queued(&mut self) -> Option<Loc> {
        let mut f = self.queue.pop_first()?;
        for _ in 0..MAX_CALLEE_HOPS {
            let Some(c) = self.runs.get(&f).and_then(|r| {
                r.edges
                    .iter()
                    .map(|e| e.target)
                    .find(|t| *t != f && self.queue.contains(t))
            }) else {
                break;
            };
            self.queue.remove(&c);
            self.queue.insert(f);
            f = c;
        }
        Some(f)
    }

    fn solve(&mut self) {
        while let Some(f) = self.next_queued() {
            let n = self.run_count.entry(f).or_insert(0);
            *n += 1;
            if *n > MAX_RUNS_PER_FUNCTION {
                continue;
            }
            let run =
                {
                    let env = Env {
                        image: &self.image,
                        summaries: &self.summaries,
                        entries: &self.entries,
                        ptrs: &self.ptrs,
                        open: &self.open,
                        boot: &self.roots,
                        cache: &self.cache,
                        runs: &self.conc,
                        stops: &self.stops,
                        depth: 0,
                        specials: &self.specials,
                        boots: &self.boots,
                    };
                    let mut st = State::entry(f.thumb);
                    let edges_only =
                        matches!(self.origins.get(&f), Some(Origin::Called | Origin::Jumped));
                    if let Some(p) = self.entry_psr.get(&f)
                        && edges_only
                        && !self.roots.contains_key(&f)
                    {
                        st.set_psr(p);
                    }
                    match self.roots.get(&f) {
                        Some(Origin::Irq) => {
                            st.regs[regs::M.index()] = Abs::K(u128::from(Mode::Irq.bits()))
                        }
                        Some(Origin::Entry) => {
                            st.regs[regs::M.index()] = Abs::K(u128::from(Mode::Sys.bits()))
                        }
                        _ => {}
                    }
                    if !self.image.platform.dynamic_caller_mode(f)
                        || st.regs[regs::M.index()].k().is_none()
                    {
                        func::run(&env, f, st, &self.no_tables)
                    } else {
                        let run = func::run(&env, f, st.clone(), &self.no_tables);
                        if run.body.keys().any(|&l| {
                            self.image.fetch(l).is_some_and(|word| {
                                env.lift(l, word).is_ok_and(|lifted| {
                                    lifted.1.insts.iter().any(
                                        |inst| matches!(inst.op, Op::Get(reg) if reg == regs::M),
                                    )
                                })
                            })
                        }) {
                            st.regs[regs::M.index()] = Abs::Top;
                            func::run(&env, f, st, &self.no_tables)
                        } else {
                            run
                        }
                    }
                };
            self.absorb(f, run);
        }
    }

    fn absorb(&mut self, f: Loc, mut run: FnRun) {
        if !run.bad_tables.is_empty() {
            self.no_tables.extend(run.bad_tables.iter().copied());
            self.queue.insert(f);
            return;
        }
        let new = run.summary.clone().unwrap_or_else(Summary::unknown);
        let sum = match self.summaries.get(&f) {
            Some(old) => old.join(&new),
            None => new,
        };
        if self.summaries.get(&f) != Some(&sum) {
            self.changes.summaries.insert(f);
            self.summaries.insert(f, sum);
            if let Some(cs) = self.callers.get(&f) {
                self.queue.extend(cs.iter().copied());
            }
            // A function that calls itself is one of its callers before
            // the edges below record it.
            if run.edges.iter().any(|e| e.target == f) {
                self.queue.insert(f);
            }
        }
        for (e, p) in run.edges.iter().zip(&run.edge_psr) {
            let site_psr = self.site_psr.entry(e.target).or_default();
            let p = match site_psr.get(&e.site) {
                Some(old) => old.iter().zip(p).map(|(x, y)| x.join(*y)).collect(),
                None => p.clone(),
            };
            if site_psr.insert(e.site, p.clone()) != Some(p) {
                let joined = site_psr
                    .values()
                    .cloned()
                    .reduce(|a, b| a.iter().zip(&b).map(|(x, y)| x.join(*y)).collect());
                if let Some(j) = joined
                    && self.entry_psr.get(&e.target) != Some(&j)
                {
                    self.entry_psr.insert(e.target, j);
                    self.queue.insert(e.target);
                }
            }
        }
        for e in &run.edges {
            self.callers.entry(e.target).or_default().insert(f);
            let o = if e.kind == crate::report::EdgeKind::Tail {
                Origin::Jumped
            } else {
                Origin::Called
            };
            self.add_entry(e.target, o);
        }
        for &a in &run.reads {
            self.readers.entry(a).or_default().insert(f);
        }
        let mut learned: Vec<(u32, u32)> = run.ptr_stores.clone();
        for &(d, s) in &run.moves {
            if self.moves.entry(s).or_default().insert(d) {
                learned.extend(self.ptrs.get(&s).into_iter().flatten().map(|v| (d, *v)));
            }
        }
        let mut new_copy = false;
        let mut new_ranges = Vec::new();
        let mut table_fns = Vec::new();
        for c in &run.copies {
            if !self
                .image
                .copies
                .iter()
                .any(|o| o.dst == c.dst && o.bytes == c.bytes)
            {
                if matches!(c.kind, CopyKind::Table(_)) {
                    if self.table_bytes + c.len() > MAX_TABLE_BYTES {
                        self.limits.insert(Limit::TableCopies);
                        continue;
                    }
                    self.table_bytes += c.len();
                }
                if let (CopyKind::Table(thumb), Ok(i)) =
                    (c.kind, u16::try_from(self.image.copies.len()))
                {
                    table_fns.push(Loc {
                        addr: c.dst,
                        thumb,
                        copy: Some(i),
                    });
                }
                self.image.copies.push(c.clone());
                self.changes.copies.push((c.dst, c.len()));
                new_copy = true;
                new_ranges.push((c.dst, c.len()));
                for (i, w) in c.bytes.as_chunks::<4>().0.iter().enumerate() {
                    let a = c.dst + 4 * i as u32;
                    if a.is_multiple_of(4) {
                        learned.push((a, u32::from_le_bytes([w[0], w[1], w[2], w[3]])));
                    }
                }
            }
        }
        self.learn(learned);
        for l in table_fns {
            self.add_root(l, Origin::AddressTaken);
        }
        for &a in &run.ptr_open {
            if self.open.insert(a) {
                self.changes.words.insert(a);
                if let Some(rs) = self.readers.get(&a) {
                    self.queue.extend(rs.iter().copied());
                }
            }
        }
        let mut new_irq = false;
        for &v in &run.irq {
            new_irq |= self.irq.insert(v);
        }
        let writes = std::mem::take(&mut run.image_writes);
        self.runs.insert(f, run);
        self.image_writes(&writes);
        if new_copy {
            let waiting: Vec<Loc> = self
                .runs
                .iter()
                .filter(|(_, r)| {
                    r.unresolved
                        .iter()
                        .any(|u| u.kind == UnresolvedKind::RamNoCopy)
                        || r.edges.iter().any(|e| {
                            new_ranges
                                .iter()
                                .any(|&(d, n)| e.target.addr.wrapping_sub(d) < n)
                        })
                })
                .map(|(l, _)| *l)
                .collect();
            self.queue.extend(waiting);
        }
        if new_copy || new_irq {
            self.resolve_irq();
        }
    }

    /// Takes the image bytes `writes` store to as variables; runs again the
    /// functions that read any new one as a constant.
    fn image_writes(&mut self, writes: &[(u32, u8)]) {
        let mut new: HashSet<u32> = HashSet::new();
        for &(a, n) in writes {
            for i in 0..u32::from(n) {
                let b = a.wrapping_add(i);
                if self.image.written.insert(b) {
                    new.insert(b);
                }
            }
        }
        if new.is_empty() {
            return;
        }
        self.changes.bytes.extend(new.iter().copied());
        let readers: Vec<Loc> = self
            .runs
            .iter()
            .filter(|(_, r)| {
                r.data
                    .iter()
                    .any(|&(a, n)| (0..u32::from(n)).any(|i| new.contains(&a.wrapping_add(i))))
            })
            .map(|(l, _)| *l)
            .collect();
        self.queue.extend(readers);
    }

    /// Adds constant words stored in RAM, and what they reach through the
    /// RAM-to-RAM copies; runs the readers of every word that changes.
    fn learn(&mut self, mut work: Vec<(u32, u32)>) {
        while let Some((a, v)) = work.pop() {
            let vals = self.ptrs.entry(a).or_default();
            if vals.contains(&v) {
                continue;
            }
            if vals.len() >= MAX_WORD_VALUES {
                self.limits.insert(Limit::WordValues);
                if self.open.insert(a) {
                    self.changes.words.insert(a);
                    if let Some(rs) = self.readers.get(&a) {
                        self.queue.extend(rs.iter().copied());
                    }
                }
                continue;
            }
            vals.insert(v);
            self.changes.words.insert(a);
            if let Some(rs) = self.readers.get(&a) {
                self.queue.extend(rs.iter().copied());
            }
            if let Some(ds) = self.moves.get(&a) {
                work.extend(ds.iter().map(|d| (*d, v)));
            }
        }
    }

    /// The functions a report lists: those the roots reach, less the ones
    /// that read instructions across the bounds of instructions of code
    /// that is more certain, in the same copy: where the two disagree on
    /// what is code, the less certain one is wrong, and so are the
    /// functions only it calls. From most certain: code the entries, hints
    /// and interrupt handlers reach; code a call or jump of any discovered
    /// function reaches; a function only a guess (a word that names an
    /// address, code in RAM that may be rewritten) made.
    fn listed(&self) -> BTreeSet<Loc> {
        let guess = |l: &Loc| {
            matches!(
                self.roots.get(l),
                Some(Origin::AddressTaken | Origin::Rewritten)
            )
        };
        let mut wrong: HashSet<Loc> = HashSet::new();
        for _ in 0..8 {
            let all: Vec<Loc> = self.roots.keys().copied().collect();
            let reach = self.reached_skipping(all, &wrong);
            let solid = self.reached_skipping(
                self.roots.keys().filter(|l| !guess(l)).copied().collect(),
                &wrong,
            );
            let mut fed: HashSet<Loc> = HashSet::new();
            for l in &reach {
                if let Some(r) = self.runs.get(l) {
                    fed.extend(r.edges.iter().map(|e| e.target).filter(|t| t != l));
                }
            }
            let mut fed_in: HashSet<Loc> = HashSet::new();
            for l in &reach {
                if let Some(r) = self.runs.get(l) {
                    fed_in.extend(
                        r.edges
                            .iter()
                            .filter(|e| e.site.copy == e.target.copy && e.target != *l)
                            .map(|e| e.target),
                    );
                }
            }
            let bytes = |keep: &dyn Fn(&Loc) -> bool| {
                let mut m: HashMap<(Option<u16>, u32), (bool, u32)> = HashMap::new();
                for l in reach.iter().filter(|l| keep(l)) {
                    for (b, n) in self.runs.get(l).iter().flat_map(|r| r.body.iter()) {
                        for i in 0..u32::from(*n) {
                            m.insert((b.copy, b.addr.wrapping_add(i)), (b.thumb, b.addr));
                        }
                    }
                }
                m
            };
            let strong = bytes(&|l| solid.contains(l));
            let medium = bytes(&|l| !solid.contains(l) && (!guess(l) || fed.contains(l)));
            let crosses = |l: &Loc, m: &HashMap<(Option<u16>, u32), (bool, u32)>| {
                self.runs.get(l).is_some_and(|r| {
                    r.body.iter().any(|(b, n)| {
                        (0..u32::from(*n)).any(|i| {
                            m.get(&(b.copy, b.addr.wrapping_add(i)))
                                .is_some_and(|&o| o != (b.thumb, b.addr))
                        })
                    })
                })
            };
            let fresh: Vec<Loc> = reach
                .iter()
                .filter(|l| !solid.contains(l))
                .filter(|l| {
                    (guess(l) || !fed_in.contains(l))
                        && l.thumb
                        && l.copy.is_some_and(|c| self.arm_copy(c))
                        || crosses(l, &strong)
                        || guess(l) && !fed.contains(l) && crosses(l, &medium)
                })
                .copied()
                .collect();
            if fresh.is_empty() {
                break;
            }
            wrong.extend(fresh);
        }
        self.reached_skipping(self.roots.keys().copied().collect(), &wrong)
    }

    fn report(&self) -> Report {
        let seen = self.listed();
        let mut rep = Report {
            copies: self.image.copies.clone(),
            limits: self.limits.clone(),
            ..Report::default()
        };
        let mut irq: BTreeSet<Loc> = BTreeSet::new();
        let mut unresolved = BTreeSet::new();
        let mut swis = BTreeSet::new();
        for l in &seen {
            let Some(r) = self.runs.get(l) else { continue };
            let mut edges = r.edges.clone();
            edges.sort_unstable();
            edges.dedup();
            rep.functions.insert(
                *l,
                Function {
                    entry: *l,
                    origin: self
                        .roots
                        .get(l)
                        .or(self.origins.get(l))
                        .copied()
                        .unwrap_or(Origin::Called),
                    instructions: r.body.clone(),
                    edges,
                    tables: r.tables.clone(),
                    returns: self.summaries.get(l).is_some_and(|s| s.returns),
                    linked: r.linked.clone(),
                },
            );
            unresolved.extend(r.unresolved.iter().cloned());
            rep.outside.extend(r.outside.iter().copied());
            swis.extend(r.swis.iter().copied());
            rep.data.extend(r.data.iter().copied());
            if self.roots.get(l) == Some(&Origin::Irq) {
                irq.insert(*l);
            }
        }
        rep.unresolved = unresolved.into_iter().collect();
        rep.swis = swis.into_iter().collect();
        rep.irq_handlers = irq.into_iter().collect();
        let mut bytes: HashSet<u32> = HashSet::new();
        for &(a, n) in &rep.data {
            for i in 0..u32::from(n) {
                bytes.insert(a.wrapping_add(i));
            }
        }
        rep.conflicts = rep
            .instructions()
            .into_iter()
            .filter(|(l, n)| (0..u32::from(*n)).any(|i| bytes.contains(&l.addr.wrapping_add(i))))
            .map(|(l, _)| l)
            .collect();
        rep
    }
}
