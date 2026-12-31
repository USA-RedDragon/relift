//! Opt-in FAST Wave64 entry. No guest shader or draw is selected here.

use super::{
    DECO_ARRAY_STRIDE, DECO_BINDING, DECO_BLOCK, DECO_DESCRIPTOR_SET, DECO_OFFSET, EXEC_LO, Inst,
    LowerError, Options, Res, STORAGE_BUFFER, STORAGE_INPUT, Tx, VCC_LO, Variant, inst, is_branch,
    layout, op, target, translate,
};
use crate::lower::fast_aot::MAX_USERS;
use crate::lower::fast_graph::{Guard, Limit};

mod turnguard;
use crate::{Decode, Isa};

const HEADER: u32 = 1;
const INDEX: u32 = 2;
const MERGED: u32 = 4;
const EXEC: u32 = 8;
const SCC: u32 = 16;
const VCC: u32 = 32;
const USERS: u32 = 64;
/// Eleven physical indices at words 10..21 and eleven values at 21..32.
pub const COMPACT_SLOTS: usize = 11;
const VECTOR: u32 = 128;
const RAN_OFF: u32 = 256;
const SCRATCH: u32 = 512;
const SCRATCH_WORDS: u32 = 16 + 12 * 128 * 5;

type Step = fn(&mut Tx, Wave) -> Res<()>;
pub(super) type Leader = Box<dyn Fn(&mut Tx, Wave) -> Res<()> + Send + Sync>;
type Emit = fn(&mut Tx, Wave, usize, &Inst) -> Res<()>;
type Inspect = fn(&mut Tx, Wave, &Plan) -> Res<()>;

#[derive(Default)]
pub(super) struct Hooks {
    pub(super) single_phase: bool,
    pub(super) log: Option<super::fast_store::Log>,
    pub(super) guards: Vec<Guard>,
    pub(super) init: Option<Step>,
    pub(super) publish: Option<Step>,
    pub(super) exchange: Option<Step>,
    pub(super) emit: Option<Emit>,
    pub(super) scalar_reads: Option<Vec<u128>>,
    pub(super) guarded: Option<u8>,
    pub(super) narrow: crate::lower::ngg::fast_narrow::ProofSet,
    pub(super) inspect: Option<Inspect>,
    pub(super) commit: Option<Step>,
    pub(super) linked: Option<Leader>,
    pub(super) scratch_words: u32,
    pub(super) ranges: Option<u32>,
    pub(super) images: u32,
    pub(super) slot_key: super::fast_body::SlotKey,
    pub(super) image_capacity: u32,
}

pub(super) struct Plan {
    waves: u32,
    users: Vec<u8>,
    rows: Vec<(u8, u64)>,
    hooks: Box<Hooks>,
    entry: EntryLayout,
}

/// Binding 0 in u32 words. Indices, values and vectors are relative to each
/// wave; images and ranges are absolute, equal to the next offset if absent.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct EntryLayout {
    pub version: u32,
    pub indices: u32,
    pub values: u32,
    pub vectors: u32,
    pub stride: u32,
    pub images: u32,
    pub ranges: u32,
    pub words: u32,
}

impl EntryLayout {
    pub const PREFIX: u32 = 48;
    pub const ROW: u32 = 66;

    fn new(waves: u32, users: usize, rows: usize, hooks: &Hooks) -> Res<Self> {
        let (slots, version) = if users <= COMPACT_SLOTS {
            (COMPACT_SLOTS as u32, 1)
        } else {
            (MAX_USERS, 3)
        };
        let indices = 10;
        let values = indices + slots;
        let vectors = values + slots;
        let stride = vectors + Self::ROW * rows as u32;
        let images = Self::PREFIX + stride * waves;
        let ranges = images + super::fast_images::words(hooks.images, hooks.image_capacity)?;
        let trailer = match hooks.ranges {
            None => 0,
            Some(capacity @ 1..=super::fast_ranges::MAX_SLOTS) => {
                capacity * super::fast_ranges::WIDTH
            }
            Some(_) => return Err(stop("range capacity")),
        };
        Ok(Self {
            version: version + u32::from(hooks.ranges.is_some()),
            indices,
            values,
            vectors,
            stride,
            images,
            ranges,
            words: ranges + trailer,
        })
    }

    fn row(self, r: usize) -> u32 {
        self.vectors + Self::ROW * r as u32
    }
}

#[derive(Clone, Copy)]
pub(super) struct Wave {
    pub(super) slot_key: super::fast_body::SlotKey,
    pub(super) index: u32,
    pub(super) waves: u32,
    pub(super) fault: u32,
    pub(super) scratch: u32,
    pub(super) log: Option<super::fast_store::Log>,
}

fn stop(why: &str) -> LowerError {
    LowerError::Unsupported(format!("FAST entry {why}"))
}

pub(super) fn valid_placement(users: &[u8]) -> bool {
    users
        .iter()
        .enumerate()
        .all(|(j, r)| *r <= 105 && *r != 3 && !users[..j].contains(r))
}

/// Internal emitter for an independently verified dense body. The caller owns
/// operand readiness, retirement, guest permissions and all publication proofs.
pub(super) fn lower(
    program: &[Inst],
    waves: u32,
    users: &[u8],
    rows: &[(u8, u64)],
    hooks: Hooks,
) -> Res<Vec<u32>> {
    lower_keyed(program, waves, users, rows, hooks).map(|(compute, _)| compute)
}

pub(super) fn lower_keyed(
    program: &[Inst],
    waves: u32,
    users: &[u8],
    rows: &[(u8, u64)],
    hooks: Hooks,
) -> Res<(Vec<u32>, EntryLayout)> {
    if !matches!(waves, 1 | 2) {
        return Err(stop("wave count"));
    }
    if users.len() > MAX_USERS as usize {
        return Err(stop("user capacity"));
    }
    if !valid_placement(users) {
        return Err(stop("user placement"));
    }
    if rows.is_empty()
        || rows.len() > 256
        || rows
            .iter()
            .enumerate()
            .any(|(j, (r, mask))| *mask == 0 || rows[..j].iter().any(|(prev, _)| r == prev))
    {
        return Err(stop("vector rows"));
    }
    if hooks.emit.is_none() {
        return Err(stop("missing body hook"));
    }
    if hooks.commit.is_some() && hooks.linked.is_some() {
        return Err(stop("ambiguous commit hook"));
    }
    if hooks.commit.is_none() && hooks.linked.is_none() {
        return Err(stop("missing commit hook"));
    }
    let map = layout(program)?;
    for (k, i) in program.iter().enumerate() {
        if i.isa != Isa::Ps5
            || matches!(i.name(), "S_TRAP" | "S_CODE_END")
            || is_branch(i.name())
                && target(program, &map, k)? <= k
                && !hooks.guards.iter().any(|g| {
                    g.latch == k && i.name() == "S_BRANCH" && map.target(k) == Some(g.header)
                })
        {
            return Err(stop("forward PS5 body"));
        }
    }
    let mut options = Options::compute_wave(users.len() as u32, [64 * waves, 1, 1], 0, 0);
    options.wave64 = true;
    options.float_mode = 0xc0;
    options.ieee = false;
    options.workgroup.as_mut().unwrap().lds_blocks = u32::from(!hooks.single_phase);
    let entry = EntryLayout::new(waves, users.len(), rows.len(), &hooks)?;
    let plan = Plan {
        entry,
        waves,
        users: users.to_vec(),
        rows: rows.to_vec(),
        hooks: Box::new(hooks),
    };
    let compute = translate(program, &options, Variant::FastEntry(plan))?;
    Ok((compute, entry))
}

pub(super) fn storage(t: &mut Tx, binding: u32) -> u32 {
    let arr = t.m.id();
    inst(&mut t.m.types, op::TYPE_RUNTIME_ARRAY, &[arr, t.u32t]);
    t.m.deco(arr, DECO_ARRAY_STRIDE, &[4]);
    let block = t.m.t_struct_unique(&[arr]);
    t.m.deco(block, DECO_BLOCK, &[]);
    t.m.member_deco(block, 0, DECO_OFFSET, &[0]);
    let var = t.io_var(STORAGE_BUFFER, block, None, None);
    t.m.deco(var, DECO_DESCRIPTOR_SET, &[0]);
    t.m.deco(var, DECO_BINDING, &[binding]);
    var
}

impl Wave {
    pub(super) fn fail(self, t: &mut Tx, bad: u32, bits: u32) {
        let flag = t.selk(bad, bits, 0);
        let old = t.ld(self.fault);
        let next = t.op(op::BITWISE_OR, old, flag);
        t.st(self.fault, next);
    }

    pub(super) fn ok(self, t: &mut Tx) -> u32 {
        let bits = t.ld(self.fault);
        t.testk(op::I_EQUAL, bits, 0)
    }

    fn ptr(self, t: &mut Tx, word: u32) -> u32 {
        let zero = t.cu(0);
        t.m.emit(op::ACCESS_CHAIN, t.pword, &[self.scratch, zero, word])
    }

    pub(super) fn store(self, t: &mut Tx, word: u32, val: u32) {
        let ptr = self.ptr(t, word);
        t.st(ptr, val);
    }

    fn require(self, t: &mut Tx, value: u32, mask: u32, bits: u32) {
        let set = t.opk(op::BITWISE_AND, value, mask);
        let missing = t.testk(op::I_NOT_EQUAL, set, mask);
        self.fail(t, missing, bits);
    }

    pub(super) fn ran_off(self, t: &mut Tx) {
        let bad = t.m.c_bool(true);
        self.fail(t, bad, RAN_OFF);
    }
}

fn load(t: &mut Tx, base: u32, offset: u32) -> u32 {
    let at = t.opk(op::I_ADD, base, offset);
    t.load_at(at)
}

impl Plan {
    pub(super) fn single_phase(&self) -> bool {
        self.hooks.single_phase
    }

    pub(super) fn begin(&self, t: &mut Tx) -> Res<Wave> {
        t.waves = Some(self.waves);
        let local = t.io_var(STORAGE_INPUT, t.u32t, None, Some(29));
        let wave = Wave {
            slot_key: self.hooks.slot_key,
            index: t.ld(local),
            waves: self.waves,
            fault: t.var(0),
            scratch: storage(t, 3),
            log: self.hooks.log,
        };
        let stride = self.entry.stride;
        let version = self.entry.version;
        let words = self.entry.words;
        let len = t.m.emit(op::ARRAY_LENGTH, t.u32t, &[t.buf, 0]);
        let wrong = t.testk(op::I_NOT_EQUAL, len, words);
        wave.fail(t, wrong, HEADER);
        let cap = t.m.emit(op::ARRAY_LENGTH, t.u32t, &[wave.scratch, 0]);
        let required = self.hooks.scratch_words.max(SCRATCH_WORDS);
        let short = t.testk(op::U_LESS_THAN, cap, required);
        wave.fail(t, short, SCRATCH);
        let ok = wave.ok(t);
        t.when(ok, |t| {
            let header = [
                version,
                words,
                self.waves,
                self.users.len() as u32,
                0xc0,
                self.rows.len() as u32,
            ];
            if self.hooks.images != 0 {
                super::fast_images::init(
                    t,
                    wave,
                    self.entry.images,
                    self.hooks.images,
                    self.hooks.image_capacity,
                );
            }
            for (k, expected) in header.into_iter().enumerate() {
                let value = t.load_word(42 + k as u32);
                let bad = t.testk(op::I_NOT_EQUAL, value, expected);
                wave.fail(t, bad, HEADER);
            }
            Ok(())
        })?;
        let offset = t.opk(op::I_MUL, wave.index, stride);
        let base = t.opk(op::I_ADD, offset, EntryLayout::PREFIX);
        let ok = wave.ok(t);
        t.when(ok, |t| {
            let valid = load(t, base, 0);
            for (mask, bits) in [(1, INDEX), (2, MERGED), (12, EXEC), (16, SCC), (96, VCC)] {
                wave.require(t, valid, mask, bits);
            }
            for word in [8, 9] {
                let valid = load(t, base, word);
                wave.require(t, valid, ((1_u64 << self.users.len()) - 1) as u32, USERS);
            }
            for (r, &(_, mask)) in self.rows.iter().enumerate() {
                let row = self.entry.row(r);
                let lo = load(t, base, row);
                let hi = load(t, base, row + 1);
                wave.require(t, lo, mask as u32, VECTOR);
                wave.require(t, hi, (mask >> 32) as u32, VECTOR);
            }
            Ok(())
        })?;
        let ok = wave.ok(t);
        t.when(ok, |t| {
            let id = load(t, base, 1);
            let wrong = t.test(op::I_NOT_EQUAL, id, wave.index);
            wave.fail(t, wrong, INDEX);
            let merged = load(t, base, 2);
            let upper = t.opk(op::SHIFT_RIGHT_LOGICAL, merged, 24);
            let index = t.opk(op::BITWISE_AND, upper, 15);
            let wrong = t.test(op::I_NOT_EQUAL, index, wave.index);
            wave.fail(t, wrong, MERGED);
            let scc = load(t, base, 5);
            let bad = t.testk(op::U_GREATER_THAN, scc, 1);
            wave.fail(t, bad, SCC);
            for (j, &reg) in self.users.iter().enumerate() {
                let slot = load(t, base, self.entry.indices + j as u32);
                let bad = t.testk(op::I_NOT_EQUAL, slot, u32::from(reg));
                wave.fail(t, bad, USERS);
            }
            Ok(())
        })?;
        let ok = wave.ok(t);
        t.when(ok, |t| {
            self.check_roots(t, wave)?;
            self.seed(t, base)
        })?;
        if let Some(capacity) = self.hooks.ranges {
            t.range_table = true;
            let ok = wave.ok(t);
            t.when(ok, |t| {
                super::fast_ranges::init(t, wave.fault, capacity, version)
            })?;
        }
        if let Some(init) = self.hooks.init {
            init(t, wave)?;
        }
        Ok(wave)
    }

    /// The source proof traces unchanged entry pairs through waited scalar
    /// descriptors at fixed offsets. A single immutable binding plus identical
    /// roots makes any reached limit equal, even for disjoint worker masks.
    fn check_roots(&self, t: &mut Tx, wave: Wave) -> Res<()> {
        for guard in &self.hooks.guards {
            let Limit::Snapshot { root, .. } = guard.limit else {
                continue;
            };
            for reg in [root, root + 1] {
                let slot = self
                    .users
                    .iter()
                    .position(|&r| r == reg)
                    .ok_or_else(|| stop("missing loop root"))?;
                if self.waves == 2 {
                    let at = EntryLayout::PREFIX + self.entry.values + slot as u32;
                    let a = t.load_word(at);
                    let b = t.load_word(at + self.entry.stride);
                    let changed = t.test(op::I_NOT_EQUAL, a, b);
                    super::fast_scalar::reject(t, wave.fault, changed, super::fast_body::LOOP_ROOT);
                }
            }
        }
        Ok(())
    }

    /// One pair of function variables per static SCC0 exit. Compare the real
    /// branch against the first waited scalar value before dispatching either
    /// successor. A failed test neither shortens the loop nor reaches commit.
    pub(super) fn check_turn(&self, t: &mut Tx, wave: Wave, k: usize, exit: u32) -> Res<()> {
        let Some(guard) = self.hooks.guards.iter().find(|g| g.exit == k) else {
            return Ok(());
        };
        let Limit::Snapshot {
            bound: reg, start, ..
        } = guard.limit
        else {
            return turnguard::check(t, wave, exit);
        };
        let ok = wave.ok(t);
        t.when(ok, |t| {
            let counter = t.var(0);
            let frozen = t.var(0);
            let used = t.ld(counter);
            let first = t.testk(op::I_EQUAL, used, 0);
            let value = t.sreg(reg);
            let old = t.ld(frozen);
            let bound = t.sel(first, value, old);
            t.st(frozen, bound);
            let changed = t.test(op::I_NOT_EQUAL, bound, value);
            let positive = t.testk(op::U_GREATER_THAN, bound, start);
            let delta = t.opk(op::I_SUB, bound, start);
            let zero = t.cu(0);
            let turns = t.sel(positive, delta, zero);
            let over = t.testk(op::U_GREATER_THAN, turns, Guard::TURNS);
            let done = t.test(op::I_EQUAL, used, turns);
            let mismatch = t.test(op::LOGICAL_NOT_EQUAL, done, exit);
            let bad = t.or_b(changed, over);
            let bad = t.or_b(bad, mismatch);
            super::fast_scalar::reject(t, wave.fault, bad, super::fast_body::LOOP_LIMIT);
            let next = t.opk(op::I_ADD, used, 1);
            t.st(counter, next);
            Ok(())
        })
    }

    fn seed(&self, t: &mut Tx, base: u32) -> Res<()> {
        for (slot, reg) in [
            (2, 3),
            (3, EXEC_LO),
            (4, EXEC_LO + 1),
            (6, VCC_LO),
            (7, VCC_LO + 1),
        ] {
            let value = load(t, base, slot);
            t.set_sreg(reg, value);
        }
        let scc = load(t, base, 5);
        let set = t.nz(scc);
        t.set_scc(set);
        for (j, &reg) in self.users.iter().enumerate() {
            let value = load(t, base, self.entry.values + j as u32);
            t.set_sreg(u32::from(reg), value);
        }
        for (r, &(reg, mask)) in self.rows.iter().enumerate() {
            let lo = t.cu(mask as u32);
            let hi = t.cu((mask >> 32) as u32);
            let data = t.opk(op::I_ADD, base, self.entry.row(r) + 2);
            t.masked_lanes(lo, Some(hi), |t, lane| {
                let at = t.op(op::I_ADD, data, lane);
                let value = t.load_at(at);
                t.set_vreg(u32::from(reg), lane, value);
                Ok(())
            })?;
        }
        Ok(())
    }

    pub(super) fn issue(&self, t: &mut Tx, wave: Wave, k: usize, i: &Inst) -> Res<()> {
        let emit = self.hooks.emit.ok_or_else(|| stop("missing body hook"))?;
        let ok = wave.ok(t);
        let Some(masks) = &self.hooks.scalar_reads else {
            return t.when(ok, |t| emit(t, wave, k, i));
        };
        let mask = *masks.get(k).ok_or_else(|| stop("scalar proof"))?;
        let guarded = self.hooks.guarded.map(|r| (r, t.reg_var(true, 0x1_0006)));
        let ok = if let Some((r, ready)) = guarded
            && mask & (1_u128 << r) != 0
        {
            let value = t.ld(ready);
            let absent = t.testk(op::I_EQUAL, value, 0);
            let bad = t.and_b(ok, absent);
            wave.fail(t, bad, USERS);
            wave.ok(t)
        } else {
            ok
        };
        t.access = Some(super::RegisterAccess::default());
        if let Some(proof) = self.hooks.narrow.get(&k) {
            t.narrow_tracking = Some(proof.tracking(i).ok_or_else(|| stop("sibling site"))?);
        } else if crate::lower::valu::wave_half::tracked(i) {
            return Err(stop("missing sibling proof"));
        }
        t.when(ok, |t| emit(t, wave, k, i))?;
        if t.narrow_tracking.is_some() {
            return Err(stop("sibling proof not consumed"));
        }
        let actual = t.access.take().ok_or_else(|| stop("scalar observation"))?;
        if let Some((r, ready)) = guarded
            && actual
                .write
                .contains(&super::Register::Scalar(u32::from(r)))
        {
            let healthy = wave.ok(t);
            t.when(healthy, |t| {
                let one = t.cu(1);
                t.st(ready, one);
                Ok(())
            })?;
        }
        if actual
            .read
            .iter()
            .any(|reg| matches!(*reg, super::Register::Scalar(n @ 0..=105) if mask & (1 << n) == 0))
        {
            return Err(stop("unsupplied user read"));
        }
        Ok(())
    }

    pub(super) fn barrier(&self, t: &mut Tx, wave: Wave) -> Res<()> {
        if let Some(publish) = self.hooks.publish {
            publish(t, wave)?;
        }
        t.rendezvous();
        if let Some(exchange) = self.hooks.exchange {
            exchange(t, wave)?;
        }
        Ok(())
    }

    pub(super) fn finish(&self, t: &mut Tx, wave: Wave, running: u32) -> Res<()> {
        let ok = wave.ok(t);
        if let Some(inspect) = self.hooks.inspect {
            t.when(ok, |t| inspect(t, wave, self))?;
        }
        let cap = t.m.emit(op::ARRAY_LENGTH, t.u32t, &[wave.scratch, 0]);
        let header = t.testk(op::U_GREATER_THAN_EQUAL, cap, 16);
        t.when(header, |t| {
            let faults = t.ld(wave.fault);
            wave.store(t, wave.index, faults);
            let end = t.opk(op::I_ADD, wave.index, 2);
            let active = t.ld(running);
            let ended = t.testk(op::I_EQUAL, active, 0);
            let good = wave.ok(t);
            let complete = t.and_b(good, ended);
            let reached = t.bit(complete);
            wave.store(t, end, reached);
            Ok(())
        })?;
        t.rendezvous();
        let first = t.testk(op::I_EQUAL, wave.index, 0);
        let leader = t.and_b(first, header);
        if let Some(linked) = &self.hooks.linked {
            return t.when(leader, |t| linked(t, wave));
        }
        let commit = self
            .hooks
            .commit
            .ok_or_else(|| stop("missing commit hook"))?;
        t.when(leader, |t| commit(t, wave))
    }
}

impl Options {
    /// Emit only an entry audit, not a shader translation. Dispatch exactly one
    /// group. Binding 0 is the immutable FAST v1 (up to eleven users) or v3 record; binding 3 is a fresh
    /// zeroed 7696-word scratch. No output command or success status is written.
    /// Word 12 reduces worker faults, 14+w records pre-barrier s3; offset
    /// 16+w*(130+64*rows) echoes physical SGPRs, SCC, wave and requested lanes.
    pub fn fast_entry_audit(waves: u32, users: &[u8], rows: &[(u8, u64)]) -> Res<Vec<u32>> {
        if rows.len() > 56 {
            return Err(stop("audit scratch capacity"));
        }
        let program = Isa::Ps5
            .decode_all(&[0xbf800000, 0xbf8a0000, 0xbf810000])
            .map_err(|_| stop("audit program"))?;
        let hooks = Hooks {
            emit: Some(|t, wave, k, i| {
                if k != 0 || i.name() != "S_NOP" {
                    return Err(stop("missing guest body hook"));
                }
                let at = t.opk(op::I_ADD, wave.index, 14);
                let value = t.sreg(3);
                wave.store(t, at, value);
                Ok(())
            }),
            inspect: Some(inspect_entry),
            commit: Some(|t, wave| {
                let mut faults = t.cu(0);
                for w in 0..wave.waves {
                    let index = t.cu(w);
                    let ptr = wave.ptr(t, index);
                    let bits = t.ld(ptr);
                    faults = t.op(op::BITWISE_OR, faults, bits);
                }
                let at = t.cu(12);
                wave.store(t, at, faults);
                Ok(())
            }),
            ..Hooks::default()
        };
        lower(&program, waves, users, rows, hooks)
    }
}

fn inspect_entry(t: &mut Tx, wave: Wave, plan: &Plan) -> Res<()> {
    let offset = t.opk(op::I_MUL, wave.index, 130 + 64 * plan.rows.len() as u32);
    let base = t.opk(op::I_ADD, offset, 16);
    for reg in [3, VCC_LO, VCC_LO + 1, EXEC_LO, EXEC_LO + 1]
        .into_iter()
        .chain(plan.users.iter().copied().map(u32::from))
    {
        let value = t.sreg(reg);
        let at = t.opk(op::I_ADD, base, reg);
        wave.store(t, at, value);
    }
    let scc = t.scc();
    let at = t.opk(op::I_ADD, base, 128);
    wave.store(t, at, scc);
    let at = t.opk(op::I_ADD, base, 129);
    wave.store(t, at, wave.index);
    for (r, &(reg, mask)) in plan.rows.iter().enumerate() {
        let lo = t.cu(mask as u32);
        let hi = t.cu((mask >> 32) as u32);
        let row = t.opk(op::I_ADD, base, 130 + 64 * r as u32);
        t.masked_lanes(lo, Some(hi), |t, lane| {
            let at = t.op(op::I_ADD, row, lane);
            let val = t.vreg(u32::from(reg), lane);
            wave.store(t, at, val);
            Ok(())
        })?;
    }
    Ok(())
}
