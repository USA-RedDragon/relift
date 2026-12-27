//! The instructions a ROM will run from RAM, predicted without running it.
//!
//! Every function found is run from its entry on a CPU whose values are
//! either known bytes or unknown: registers start unknown (the cartridge
//! entry starts with the banks mapped at reset), ROM reads give the image's
//! bytes (the window only while its bank is known), and RAM reads give what
//! the same path stored. Calls are followed into the callee; a callee that
//! runs too long without returning to it from a call of its own, or whose
//! path ends, is left as if it had returned with the caller's registers but
//! `a` and the flags unknown. A branch on an unknown flag goes on along
//! the fall-through and forks the other way with a smaller budget. When the
//! first path ends before its budget, the newest fork taken at a branch in
//! RAM code goes on with the rest of it, as a test driver's compare routine
//! in RAM over memory whose bytes are not known may have guessed the
//! failure. A path
//! ends at an unknown transfer, at a state it has been in before, at a ROM
//! location the analysis did not decode, or when its budget is spent. Loops
//! with known counts therefore run to the end: a copy of a routine from a
//! ROM table, through any helper, stores the routine's bytes, and a
//! generator that writes opcodes with immediates stores those opcodes. Code
//! copied to RAM runs on the same path, so code it stores is found too.
//!
//! A path that jumps from ROM into RAM, as a test driver does when it hands
//! control to a test it copied there, gets a budget of its own for that
//! code; when the path ends there it goes on, with its memory but unknown
//! registers, at the ROM targets of the jumps that code holds, so the
//! driver's next round copies its next test. When that code goes back to
//! ROM itself, the path goes on with the budget it had before the jump
//! and the steps it ran in RAM, and after [`MAX_LAUNCHES`] such jumps its
//! jumps into RAM get no budget of their own. After a `halt` in RAM the
//! decoding also goes on where the HALT bug ends the instruction after it,
//! which reads its own opcode again as its first operand byte and so ends
//! one byte early. A `halt` or `ei` with the
//! interrupt master enable set and known enabled interrupts calls the
//! handler of the first and forks into the others, a write to `$FF46`
//! copies the OAM DMA source, and one to `$FF55` the CGB's VRAM DMA source.
//! A loop left on a branch the path did not know forgets the registers one
//! more round of it changes. A return that pops OAM while the OAM DMA may
//! hold it, which then reads `$FF`, forks to the addresses that gives.
//! While that DMA may still hold the bus, an instruction the path runs in
//! RAM below OAM may fetch the DMA's byte instead of its own, so every byte
//! the DMA copies is also predicted there (a CB with the byte after it). A
//! path that runs more than 256 NOPs in a row the program made, a sweep
//! through cleared memory, ends.
//!
//! Every instruction a path runs in RAM is predicted, and so is the code
//! decoded from the bytes a path holds where it jumps into RAM from ROM.
//! Every byte stored at a known RAM address also joins that address's value
//! set (with the WRAM bank in effect, on a colour cartridge), marked as
//! copied when the byte was read from ROM and generated otherwise. The
//! code is then decoded from the RAM targets of the transfers the analysis
//! found, of the direct jumps and calls from ROM the paths took, and of the
//! calls and jumps in copied code that no path ran: at each address every
//! opcode of the set is a candidate (at an address a path ran, only the
//! opcodes it ran there) and gives its own next address from its length; a
//! CB prefix takes the keys of the byte after it. A set holds the bytes of
//! every test a driver copied to the same place, so a jump whose target
//! bytes vary is followed only into copied bytes, and decoding stops after a
//! run of copied NOPs, the padding after a routine.

use std::collections::{BTreeMap, BTreeSet};

use relift_cpu_sm83::{BASE, CB};

use crate::bankmodel::{BankModel, BankReg};
use crate::fx::{FxMap, FxSet};
use crate::loc::Loc;

/// M-cycles after the write that starts an OAM DMA in which a CPU read may
/// still meet it: its 160 transfers and its start-up.
const DMA_CYCLES: i32 = 162;

/// M-cycles by which a walk ([`Machine::walk`]) widens the DMA byte the
/// path's count of M-cycles names, on each side: the start-up and the
/// cycle of the write are not modelled to the M-cycle.
const DMA_PHASE: i32 = 2;

/// Most M-cycles a path's count may miss (conditions it did not know,
/// HALT) for a walk to follow the DMA's bytes in order; past it the walk
/// takes every byte the DMA moves at every fetch.
const DMA_SLACK: i32 = 32;

/// Most (address, DMA byte) states one walk of the instructions run during
/// an OAM DMA visits before it gives up. A walk that gives up adds nothing
/// but its start to the unbounded addresses: one past this bound runs
/// bytes the DMA moves from data, through a source no real program uses
/// while it runs from the same bus, and its thousands of ROM roots only
/// seed false functions and RAM code.
const CONFLICT_STATES: usize = 1 << 16;

/// Addresses from an I/O register a transfer goes to that are lifted with
/// every opcode: its instruction and the one after it.
const IO_RUN: u16 = 4;

/// Most instructions [`Machine::widen`] runs for one round of a loop.
const WIDEN_STEPS: u32 = 256;

/// Most times one root's main path, stuck in a jump to itself with no
/// interrupt to leave it, goes on as the path forked last.
const MAX_PROMOTIONS: usize = 64;

/// Most distinct bytes one fetch of a walk of the instructions run during
/// an OAM DMA ([`Machine::walk`]) may see from the DMA, the bytes it moves
/// in the M-cycles the fetch may fall in: past it the source is not known
/// well enough to bound what the CPU fetches outside OAM (which reads
/// `$FF`).
const CONFLICT_BYTES: u32 = 32;

/// Most targets one jump or call run during an OAM DMA may have.
const CONFLICT_TARGETS: usize = 256;

/// Most opcode keys decoded from one RAM address's value set; an address
/// with more is listed in [`RamOps::wide`] instead.
pub const MAX_KEYS: usize = 32;

/// Instructions the first path of one function may run, callees included.
const ROOT_STEPS: u32 = 1 << 22;

/// Instructions each path forked at an unknown branch may run.
const FORK_STEPS: u32 = 1 << 12;

/// Instructions all forked paths of one function may run.
const FORKS_STEPS: u32 = 1 << 16;

/// Instructions a call may run before the path gives it up and goes on
/// after it.
const CALL_STEPS: u32 = 1 << 18;

/// Most forked paths of one function waiting to run; the oldest is
/// dropped for a new one.
const MAX_PENDING: usize = 64;

/// Instructions a path may run in RAM code it jumped to from ROM before it
/// goes on at that code's exits to ROM.
const LAUNCH_STEPS: u32 = 1 << 24;

/// Most times the paths of one function go on at the exits of RAM code.
const MAX_LAUNCHES: usize = 64;

/// Most states one function's paths remember having been in; the
/// memory starts again when it is full.
const MAX_SEEN: usize = 1 << 16;

/// Most calls a path follows inside each other.
const MAX_FRAMES: usize = 32;

/// Most instructions predicted from one transfer target.
const MAX_PER_ENTRY: usize = 4096;

/// Most addresses in a row holding nothing but a NOP the program made
/// before decoding stops: cleared RAM, which the runtime runs as a NOP
/// sled. A `$00` or `$FF` among other values is taken as the fill of RAM
/// cleared before the code was stored, and decoding does not go on past it.
const NOP_RUN: u32 = 4;

/// Most NOPs the program made that a path runs in a row in RAM before it
/// ends: a sweep through cleared memory, such as a jump into cleared VRAM,
/// rather than a NOP sled of a timing test.
const RAN_NOP_RUN: u32 = 256;

/// Most copied NOPs in a row decoded: ROM padding copied with a routine,
/// past which the routine has ended.
const COPIED_NOP_RUN: u32 = 32;

/// Where the opcode byte of a predicted instruction came from.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub enum RamClass {
    /// A byte read from ROM and stored, as a copy loop does.
    Copied,
    /// A byte the program made: an immediate or a computed value.
    Generated,
}

impl RamClass {
    /// A short name.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            RamClass::Copied => "copied",
            RamClass::Generated => "generated",
        }
    }
}

/// One instruction predicted to run in RAM.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub struct RamOp {
    /// The address.
    pub addr: u16,
    /// The opcode, or `0x100 | byte` after a CB prefix.
    pub key: u16,
    /// Where the opcode byte came from.
    pub class: RamClass,
}

/// The instructions predicted to run in RAM.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct RamOps {
    /// Address and key, each once.
    pub ops: Vec<RamOp>,
    /// The entry addresses decoded from: transfers into RAM.
    pub entries: Vec<u16>,
    /// Addresses on a decoded path whose value set holds more than
    /// [`MAX_KEYS`] opcode keys; nothing past them is predicted.
    pub wide: Vec<u16>,
    /// ROM instructions a path ran while its OAM DMA may hold the bus, as
    /// (bank, address, opcode): the CPU fetches the DMA's byte there rather
    /// than the ROM's, so each opcode the DMA copies is listed (CB prefixes
    /// left out), and the address after a `STOP`, where a speed switch may
    /// fetch the `STOP`'s second byte. An opcode plus 0x100 is one the CPU
    /// fetched there without moving its program counter, as the HALT bug
    /// does.
    pub live: Vec<(u16, u16, u16)>,
    /// ROM locations the CPU may run from after it ran bytes an OAM DMA
    /// put on the bus: roots the functions must cover.
    pub roots: Vec<Loc>,
    /// Addresses where the instructions the CPU may run during an OAM DMA
    /// could not be bounded (a computed jump, too many targets, an unknown
    /// bank): nothing past them is predicted.
    pub unbounded: Vec<u16>,
    /// Runs of work RAM and high RAM, as [start, end), that a path filled
    /// with bytes it read from the window of a ROM bank it did not know:
    /// the program chooses that bank as it runs, so the code it copies
    /// there is not predicted, and the release runtime runs it on the
    /// interpreter as code written at run time.
    pub unbound: Vec<(u16, u16)>,
    /// Runs of VRAM, as [start, end), that a transfer goes to and no path
    /// stored into: the boot ROM leaves VRAM cleared (on a colour
    /// cartridge, where it leaves no logo there), so they run as `NOP`s.
    /// One that reaches cart RAM goes on there, which reads `$FF` while it
    /// is disabled or missing, whatever was stored there.
    pub sleds: Vec<(u16, u16)>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
enum Src {
    Imm,
    Rom,
    Calc,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
struct B {
    v: Option<u8>,
    s: Src,
}

const U: B = B {
    v: None,
    s: Src::Calc,
};

fn calc(v: Option<u8>) -> B {
    B { v, s: Src::Calc }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
enum Sp {
    Abs(u16),
    Rel(u16),
    Unknown,
}

const RA: usize = 7;
const RH: usize = 4;
const RL: usize = 5;
const UNKNOWN_BANK: u8 = 8;
const STACK_KEY: u32 = 1 << 24;

#[derive(Clone, Copy)]
struct Frame {
    r: [B; 8],
    ret: u16,
    sp: Sp,
    lo: Option<u16>,
    hi: Option<u8>,
    cart_selector: Option<u8>,
    svbk: Option<u8>,
    at: u32,
    resumable: bool,
}

/// The memory a path stored, in pages shared between the paths forked
/// from each other until one of them stores into the page.
#[derive(Clone, Default)]
struct Mem {
    pages: FxMap<u32, std::rc::Rc<[B; 256]>>,
}

impl Mem {
    fn get(&self, k: u32) -> B {
        self.pages
            .get(&(k >> 8))
            .map_or(U, |pg| pg[(k & 0xFF) as usize])
    }

    fn insert(&mut self, k: u32, b: B) -> B {
        let pg = self
            .pages
            .entry(k >> 8)
            .or_insert_with(|| std::rc::Rc::new([U; 256]));
        std::mem::replace(&mut std::rc::Rc::make_mut(pg)[(k & 0xFF) as usize], b)
    }
}

#[derive(Clone)]
struct Path {
    r: [B; 8],
    z: Option<bool>,
    n: Option<bool>,
    h: Option<bool>,
    c: Option<bool>,
    sp: Sp,
    pc: u16,
    lo: Option<u16>,
    hi: Option<u8>,
    cart_selector: Option<u8>,
    svbk: Option<u8>,
    mem: Mem,
    memh: u64,
    steps: u32,
    limit: u32,
    frames: Vec<Frame>,
    ie: Option<u8>,
    ime: Option<bool>,
    main: bool,
    free: bool,
    launch: Option<Launch>,
    nops: u32,
    ram_fork: bool,
    /// Jumps from ROM into RAM that got a budget of their own.
    launched: usize,
    dma: Option<Dma>,
    /// The CGB's VRAM DMA source and destination registers, `$FF51` to
    /// `$FF54`.
    hdma: [Option<u8>; 4],
}

/// An OAM DMA a path started.
#[derive(Clone)]
struct Dma {
    src: u16,
    /// M-cycles the path counted since the write that started it, at the
    /// least cost of what it did not know.
    elapsed: i32,
    /// M-cycles the count may miss.
    slack: i32,
    /// The source bytes the path knows, in transfer order.
    seq: std::sync::Arc<[Option<u8>]>,
    /// Whether the instructions the CPU may run while it holds the bus
    /// were walked ([`Machine::walk`]): once covers every later step.
    walked: bool,
    /// Whether the instruction that started it is the one running: its
    /// M-cycles come before the count.
    fresh: bool,
}

#[derive(Clone)]
struct Launch {
    exits: Vec<u16>,
    start: u32,
    limit: u32,
}

impl Path {
    fn resume(&mut self) -> bool {
        while let Some(fr) = self.frames.pop() {
            if !fr.resumable {
                continue;
            }
            self.r = fr.r;
            self.r[RA] = U;
            (self.z, self.n, self.h, self.c) = (None, None, None, None);
            self.sp = fr.sp;
            self.pc = fr.ret;
            self.lo = fr.lo;
            self.hi = fr.hi;
            self.cart_selector = fr.cart_selector;
            self.svbk = fr.svbk;
            for f in &mut self.frames {
                f.at = self.steps;
            }
            return true;
        }
        false
    }
}

fn mix(mut x: u64) -> u64 {
    x = (x ^ (x >> 30)).wrapping_mul(0xBF58_476D_1CE4_E5B9);
    x = (x ^ (x >> 27)).wrapping_mul(0x94D0_49BB_1331_11EB);
    x ^ (x >> 31)
}

fn bhash(b: B) -> u64 {
    let s = match b.s {
        Src::Imm => 1,
        Src::Rom => 2,
        Src::Calc => 3,
    };
    b.v.map_or(0x1000, u64::from) | s << 16
}

#[derive(Clone, Copy, Default)]
struct Cell {
    known: [u64; 4],
    copied: [u64; 4],
}

impl Cell {
    fn add(&mut self, v: u8, copied: bool) {
        let (w, b) = (usize::from(v >> 6), 1u64 << (v & 63));
        self.known[w] |= b;
        if copied {
            self.copied[w] |= b;
        }
    }

    fn join(&mut self, o: &Cell) {
        for i in 0..4 {
            self.known[i] |= o.known[i];
            self.copied[i] |= o.copied[i];
        }
    }

    fn values(&self) -> impl Iterator<Item = u8> + '_ {
        (0..=255u8).filter(|v| self.known[usize::from(v >> 6)] & (1 << (v & 63)) != 0)
    }

    fn count(&self) -> usize {
        self.known.iter().map(|w| w.count_ones() as usize).sum()
    }

    fn class(&self, v: u8) -> RamClass {
        if self.copied[usize::from(v >> 6)] & (1 << (v & 63)) != 0 {
            RamClass::Copied
        } else {
            RamClass::Generated
        }
    }
}

#[derive(Default)]
struct Found {
    stores: FxMap<(u16, u8), Cell>,
    entries: FxSet<(u16, u8)>,
    ran: FxMap<(u16, u16), RamClass>,
    live: FxSet<(u16, u16, u16)>,
    roots: FxSet<Loc>,
    unbounded: FxSet<u16>,
    unbound: FxSet<u16>,
    walks: FxSet<Walk>,
}

/// A walk [`Machine::walk`] is asked for: the DMA a path started and where
/// the CPU first may meet it, at `at` M-cycles after the write.
#[derive(Clone, PartialEq, Eq, Hash)]
struct Walk {
    start: u16,
    bank: Option<u16>,
    bucket: u8,
    src: u16,
    at: i32,
    slack: i32,
    seq: std::sync::Arc<[Option<u8>]>,
}

impl Found {
    fn join(&mut self, o: Found) {
        self.live.extend(o.live);
        self.roots.extend(o.roots);
        self.unbounded.extend(o.unbounded);
        self.unbound.extend(o.unbound);
        self.walks.extend(o.walks);
        for (k, c) in o.stores {
            self.stores.entry(k).or_default().join(&c);
        }
        self.entries.extend(o.entries);
        for (k, c) in o.ran {
            let e = self.ran.entry(k).or_insert(c);
            *e = (*e).min(c);
        }
    }
}

struct Machine<'a> {
    rom: &'a [u8],
    model: &'a BankModel,
    cgb: bool,
    nibbles: bool,
    code: &'a FxSet<Loc>,
    whole: &'a BTreeSet<u16>,
}

fn norm(a: u16) -> u16 {
    if (0xE000..0xFE00).contains(&a) {
        a - 0x2000
    } else {
        a
    }
}

fn is_ram(a: u16) -> bool {
    a >= 0x8000 && !(0xFEA0..0xFF80).contains(&a) && a != 0xFFFF
}

fn is_oam(a: u16) -> bool {
    (0xFE00..0xFEA0).contains(&a)
}

fn banked(a: u16) -> bool {
    (0xD000..0xE000).contains(&a)
}

impl Machine<'_> {
    fn decoded(&self, p: &Path) -> bool {
        if p.pc >= 0x8000 || p.free {
            return true;
        }
        if p.pc < 0x4000 {
            return true;
        }
        self.bank(p, p.pc).is_some_and(|bank| {
            self.whole.contains(&bank) || self.code.contains(&Loc { bank, addr: p.pc })
        })
    }

    /// Whether a CPU read of `addr` may meet an OAM DMA from `src`: OAM,
    /// which reads `$FF` while the DMA writes it, and the 4 KiB blocks on
    /// the bus of the source, which on the CGB leaves work RAM out for a
    /// cartridge source and in for a work RAM one.
    fn dma_conflicts(&self, src: u16, addr: u16) -> bool {
        if is_oam(addr) {
            return true;
        }
        if addr >= 0xFE00 {
            return false;
        }
        let top = if self.cgb { 0xE000 } else { 0x1_0000 };
        let mask: u16 = match u32::from(src) {
            0x8000..0xA000 => 0x0300,
            s if s < 0xC000 => 0xFCFF,
            s if s < top => {
                if self.cgb {
                    0xF000
                } else {
                    0xFCFF
                }
            }
            _ => {
                if self.cgb {
                    0xFCFF
                } else {
                    0
                }
            }
        };
        (mask >> (addr >> 12)) & 1 != 0
    }

    /// Asks for a walk of the instructions the CPU may run from `start`
    /// while the OAM DMA `d` may hold the bus ([`Machine::walk`]), once all
    /// paths ran.
    fn conflict(&self, p: &Path, f: &mut Found, d: &Dma, start: u16) {
        f.walks.insert(Walk {
            start,
            bank: self.bank(p, start),
            bucket: self.bucket(p, 0xD000),
            src: d.src,
            at: d.elapsed,
            slack: d.slack,
            seq: d.seq.clone(),
        });
    }

    /// What memory may hold at `a` during the walk `w`, as a bit set.
    fn walk_memory(&self, stores: &FxMap<(u16, u8), Cell>, w: &Walk, a: u16) -> [u64; 4] {
        let mut set = [0u64; 4];
        if a < 0x8000 {
            let off = if a < 0x4000 {
                Some(usize::from(a))
            } else {
                w.bank
                    .map(|b| usize::from(b) * 0x4000 + usize::from(a - 0x4000))
            };
            if let Some(v) = off.and_then(|o| self.rom.get(o)) {
                set[usize::from(v >> 6)] |= 1 << (v & 63);
            }
        } else if is_ram(a) {
            set = cell_at(stores, a, w.bucket, self.cgb).known;
        }
        set
    }

    /// Every instruction the CPU may run from the walk's start while its
    /// OAM DMA may still hold the bus: a fetch from an address on the DMA's
    /// bus sees the byte the DMA moves in that M-cycle (from OAM, `$FF`), the byte at the
    /// path's count of M-cycles give or take [`DMA_PHASE`] and the count's
    /// slack, and memory's byte before and after the transfer. Records the
    /// lifted variants those need (live ROM forms and RAM keys by fetched
    /// opcode), the ROM addresses the CPU may go on from as roots, and the
    /// RAM addresses as entries.
    fn walk(&self, w: &Walk, stores: &FxMap<(u16, u8), Cell>, f: &mut Found) {
        let mut g = Found::default();
        self.walk_inner(w, stores, &mut g);
        if g.unbounded.contains(&w.start) {
            f.unbounded.insert(w.start);
        } else {
            f.join(g);
        }
    }

    /// [`Machine::walk`] without the check that it stayed bounded.
    fn walk_inner(&self, w: &Walk, stores: &FxMap<(u16, u8), Cell>, f: &mut Found) {
        let by: Vec<[u64; 4]> = (0..0xA0u16)
            .map(|i| match w.seq.get(usize::from(i)).copied().flatten() {
                Some(v) => {
                    let mut s = [0u64; 4];
                    s[usize::from(v >> 6)] |= 1 << (v & 63);
                    s
                }
                None => {
                    let a = w.src | i;
                    let c = cell_at(stores, a, w.bucket, self.cgb);
                    if is_ram(a) && c.count() > 0 {
                        c.known
                    } else {
                        [u64::MAX; 4]
                    }
                }
            })
            .collect();
        let width = if w.slack > DMA_SLACK {
            DMA_CYCLES + DMA_PHASE
        } else {
            w.slack + 2 * DMA_PHASE
        };
        let span = usize::try_from(width).unwrap_or(0) + 1;
        let widest = (0..by.len())
            .map(|i| {
                let mut set = [0u64; 4];
                for b in &by[i.saturating_sub(span - 1)..=i] {
                    for k in 0..4 {
                        set[k] |= b[k];
                    }
                }
                set.iter().map(|b| b.count_ones()).sum::<u32>()
            })
            .max()
            .unwrap_or(0);
        let wide = widest > CONFLICT_BYTES;
        let fetch = |a: u16, lo: i32| -> [u64; 4] {
            let mut set = [0u64; 4];
            let mut mem = !self.dma_conflicts(w.src, a);
            if !mem {
                for j in lo..=lo + width {
                    match usize::try_from(j).ok().and_then(|j| by.get(j)) {
                        Some(_) if is_oam(a) => set[3] |= 1 << 63,
                        Some(b) => {
                            for k in 0..4 {
                                set[k] |= b[k];
                            }
                        }
                        None => mem = true,
                    }
                }
            }
            if mem {
                let m = self.walk_memory(stores, w, a);
                for k in 0..4 {
                    set[k] |= m[k];
                }
            }
            set
        };
        let bits =
            |s: [u64; 4]| (0..=255u8).filter(move |&v| s[usize::from(v >> 6)] >> (v & 63) & 1 != 0);
        let count = |s: [u64; 4]| s.iter().map(|b| b.count_ones() as usize).sum::<usize>();
        let mut seen: FxSet<(u16, i32)> = FxSet::default();
        let mut todo = vec![(w.start, w.at - DMA_PHASE)];
        while let Some((pc, lo)) = todo.pop() {
            if !seen.insert((pc, lo)) {
                continue;
            }
            if seen.len() > CONFLICT_STATES {
                f.unbounded.insert(w.start);
                return;
            }
            let at_bank = if pc < 0x4000 { Some(0) } else { w.bank };
            if pc < 0x8000 {
                match at_bank {
                    Some(b) => {
                        f.roots.insert(Loc { bank: b, addr: pc });
                    }
                    None => {
                        f.unbounded.insert(pc);
                        continue;
                    }
                }
            } else if is_ram(pc) {
                f.entries.insert((norm(pc), w.bucket));
            }
            if lo > DMA_CYCLES || !(0..3).any(|i| self.dma_conflicts(w.src, pc.wrapping_add(i))) {
                continue;
            }
            if wide
                && (0..3).any(|i| {
                    let a = pc.wrapping_add(i);
                    self.dma_conflicts(w.src, a) && !is_oam(a)
                })
            {
                f.unbounded.insert(w.start);
                return;
            }
            let o1 = fetch(pc.wrapping_add(1), lo + 1);
            let o2 = fetch(pc.wrapping_add(2), lo + 2);
            for v in bits(fetch(pc, lo)) {
                let info = &BASE[usize::from(v)];
                let len = if v == 0xCB { 2 } else { u16::from(info.length) };
                if (0..len).any(|i| self.dma_conflicts(w.src, pc.wrapping_add(i))) {
                    if pc >= 0x8000 {
                        if v == 0xCB {
                            for c in bits(o1) {
                                f.ran
                                    .entry((pc, 0x100 | u16::from(c)))
                                    .or_insert(RamClass::Generated);
                            }
                        } else {
                            f.ran
                                .entry((pc, u16::from(v)))
                                .or_insert(RamClass::Generated);
                        }
                    } else if v != 0xCB
                        && let Some(b) = at_bank
                    {
                        f.live.insert((b, pc, u16::from(v)));
                    }
                }
                let fall = pc.wrapping_add(len);
                let cost = |c: u8| lo + i32::from(c.max(1));
                let plain = if v == 0xCB {
                    lo + 2
                } else {
                    cost(info.cycles.not_taken)
                };
                let taken = cost(info.cycles.taken);
                let rel = |e: u8| fall.wrapping_add_signed(i16::from(e as i8));
                let mut abs = |todo: &mut Vec<(u16, i32)>| {
                    if count(o1) * count(o2) > CONFLICT_TARGETS {
                        f.unbounded.insert(pc);
                        return;
                    }
                    for l in bits(o1) {
                        for h in bits(o2) {
                            todo.push((u16::from_le_bytes([l, h]), taken));
                        }
                    }
                };
                match v {
                    0x18 => todo.extend(bits(o1).map(|e| (rel(e), taken))),
                    0x20 | 0x28 | 0x30 | 0x38 => {
                        todo.push((fall, plain));
                        todo.extend(bits(o1).map(|e| (rel(e), taken)));
                    }
                    0xC3 => abs(&mut todo),
                    0xC2 | 0xCA | 0xD2 | 0xDA | 0xCD | 0xC4 | 0xCC | 0xD4 | 0xDC => {
                        todo.push((fall, plain));
                        abs(&mut todo);
                    }
                    0xC9 | 0xD9 | 0xD3 | 0xDB | 0xDD | 0xE3 | 0xE4 | 0xEB | 0xEC | 0xED | 0xF4
                    | 0xFC | 0xFD => {}
                    0xE9 => {
                        f.unbounded.insert(pc);
                    }
                    0x76 => todo.push((fall, plain + DMA_CYCLES)),
                    _ if v & 0xC7 == 0xC7 => {
                        todo.push((fall, plain));
                        todo.push((u16::from(v & 0x38), plain));
                    }
                    _ => todo.push((fall, plain)),
                }
            }
        }
    }

    fn bank(&self, p: &Path, addr: u16) -> Option<u16> {
        let (lo, hi) = if self.model.split_rom() {
            if !BankModel::mbc6_rom_selected(u16::from(p.cart_selector?), addr) {
                return None;
            }
            (
                if addr < 0x6000 {
                    p.lo
                } else {
                    p.hi.map(u16::from)
                },
                None,
            )
        } else {
            (p.lo, p.hi)
        };
        match self.model.resolve(lo, hi) {
            Some(Ok(b)) => Some(b),
            _ => None,
        }
    }

    fn rom_at(&self, l: Loc) -> Option<u8> {
        let o = relift_gb_formats::banks::RomMap::for_rom(self.rom)
            .offset(usize::from(l.bank), l.addr)?;
        self.rom.get(o).copied()
    }

    fn rom_byte(&self, p: &Path, a: u16) -> Option<u8> {
        let bank = if a < 0x4000 { 0 } else { self.bank(p, a)? };
        self.rom_at(Loc { bank, addr: a })
    }

    fn bucket(&self, p: &Path, a: u16) -> u8 {
        if !banked(a) {
            0
        } else if !self.cgb {
            1
        } else {
            p.svbk.unwrap_or(UNKNOWN_BANK)
        }
    }

    fn key(&self, p: &Path, a: u16) -> u32 {
        let a = norm(a);
        u32::from(self.bucket(p, a)) << 16 | u32::from(a)
    }

    fn read(&self, p: &Path, a: Option<u16>) -> B {
        let Some(a) = a else { return U };
        if a < 0x8000 {
            return B {
                v: self.rom_byte(p, a),
                s: Src::Rom,
            };
        }
        if !is_ram(a) || (self.nibbles && (0xA000..0xC000).contains(&a)) {
            return U;
        }
        p.mem.get(self.key(p, a))
    }

    fn put(p: &mut Path, k: u32, b: B) {
        let old = p.mem.insert(k, b);
        let kh = u64::from(k) << 20;
        if old != U {
            p.memh ^= mix(kh ^ bhash(old));
        }
        if b != U {
            p.memh ^= mix(kh ^ bhash(b));
        }
    }

    fn write(&self, p: &mut Path, f: &mut Found, a: Option<u16>, b: B) {
        let Some(a) = a else { return };
        if let Some(shift) = self.model.mbc6_flash_port(a) {
            let bits = b.v.map_or(0, |n| if n & 8 == 0 { 1 } else { 2 });
            p.cart_selector =
                Some((p.cart_selector.unwrap_or(0) & !(3 << shift)) | (bits << shift));
            return;
        }
        let reg = match self.model.tama5_port(a) {
            Some(true) => {
                p.cart_selector = b.v;
                return;
            }
            Some(false) => {
                let Some(selector) = p.cart_selector else {
                    p.lo = None;
                    p.hi = None;
                    return;
                };
                BankModel::tama5_register(u16::from(selector))
            }
            None => self.model.classify(a),
        };
        if let Some(reg) = reg {
            let v = b.v.map(|v| self.model.register_value(reg, v));
            match reg {
                BankReg::Lo => p.lo = v,
                BankReg::Hi => p.hi = v.map(|v| u8::try_from(v).unwrap_or(0)),
            }
        }
        if a < 0x8000 || self.model.tama5_port(a).is_some() {
            return;
        }
        if a == 0xFF70 {
            p.svbk = b.v.map(|v| (v & 7).max(1));
            return;
        }
        if a == 0xFFFF {
            p.ie = b.v;
            return;
        }
        if self.cgb && (0xFF51..0xFF55).contains(&a) {
            p.hdma[usize::from(a - 0xFF51)] = b.v;
            return;
        }
        if self.cgb && a == 0xFF55 {
            self.vram_dma(p, f, b.v);
            return;
        }
        if a == 0xFF46 {
            if let Some(v) = b.v {
                let src = u16::from(v) << 8;
                let seq: std::sync::Arc<[Option<u8>]> =
                    (0..0xA0).map(|i| self.read(p, Some(src | i)).v).collect();
                p.dma = Some(Dma {
                    src,
                    elapsed: 0,
                    slack: 0,
                    seq,
                    walked: false,
                    fresh: true,
                });
                for i in 0..0xA0 {
                    let b = self.read(p, Some(src | i));
                    self.write(p, f, Some(0xFE00 | i), b);
                }
            }
            return;
        }
        if !is_ram(a) {
            return;
        }
        let k = self.key(p, a);
        Self::put(p, k, b);
        let a = norm(a);
        let bucket = self.bucket(p, a);
        let cell = f.stores.entry((a, bucket)).or_default();
        if let Some(v) = b.v {
            cell.add(v, b.s == Src::Rom);
        } else if b.s == Src::Rom && a >= 0xC000 {
            f.unbound.insert(a);
        }
    }

    /// A write of `v` to `$FF55`, which starts a VRAM DMA: its blocks are
    /// copied at once, a general DMA's as the hardware does and an HBlank
    /// DMA's as it will by the end, and the registers move past them. The
    /// opcode of the next instruction may be fetched before the copy, so a
    /// next instruction in VRAM is predicted with the byte it held too, and
    /// the code after that one.
    fn vram_dma(&self, p: &mut Path, f: &mut Found, v: Option<u8>) {
        let regs = (p.hdma[0], p.hdma[1], p.hdma[2], p.hdma[3]);
        let (Some(v), (Some(sh), Some(sl), Some(dh), Some(dl))) = (v, regs) else {
            return;
        };
        if (0x8000..0xA000).contains(&p.pc)
            && let Some(op) = self.read(p, Some(p.pc)).v.filter(|&op| op != 0xCB)
        {
            f.ran
                .entry((p.pc, u16::from(op)))
                .or_insert(RamClass::Generated);
            let next = p.pc.wrapping_add(u16::from(BASE[usize::from(op)].length));
            if is_ram(next) {
                f.entries.insert((next, self.bucket(p, next)));
            }
        }
        let src = u16::from_be_bytes([sh, sl]) & 0xFFF0;
        let dst = 0x8000 | (u16::from_be_bytes([dh, dl]) & 0x1FF0);
        let len = (u16::from(v & 0x7F) + 1) * 16;
        for i in 0..len {
            let b = self.read(p, Some(src.wrapping_add(i)));
            self.write(p, f, Some(0x8000 | (dst.wrapping_add(i) & 0x1FFF)), b);
        }
        let [sh, sl] = src.wrapping_add(len).to_be_bytes();
        let [dh, dl] = dst.wrapping_add(len).to_be_bytes();
        p.hdma = [Some(sh), Some(sl), Some(dh & 0x1F), Some(dl)];
    }

    fn push(&self, p: &mut Path, f: &mut Found, hi: B, lo: B) {
        match p.sp {
            Sp::Abs(s) => {
                let s = s.wrapping_sub(2);
                p.sp = Sp::Abs(s);
                self.write(p, f, Some(s.wrapping_add(1)), hi);
                self.write(p, f, Some(s), lo);
            }
            Sp::Rel(s) => {
                let s = s.wrapping_sub(2);
                p.sp = Sp::Rel(s);
                Self::put(p, STACK_KEY | u32::from(s.wrapping_add(1)), hi);
                Self::put(p, STACK_KEY | u32::from(s), lo);
            }
            Sp::Unknown => {}
        }
    }

    fn pop(&self, p: &mut Path) -> (B, B) {
        match p.sp {
            Sp::Abs(s) => {
                p.sp = Sp::Abs(s.wrapping_add(2));
                (self.read(p, Some(s.wrapping_add(1))), self.read(p, Some(s)))
            }
            Sp::Rel(s) => {
                p.sp = Sp::Rel(s.wrapping_add(2));
                let g = |o: u16| p.mem.get(STACK_KEY | u32::from(o));
                (g(s.wrapping_add(1)), g(s))
            }
            Sp::Unknown => (U, U),
        }
    }
}

fn pair(p: &Path, h: usize, l: usize) -> Option<u16> {
    Some(u16::from_be_bytes([p.r[h].v?, p.r[l].v?]))
}

fn set_pair(p: &mut Path, h: usize, l: usize, v: Option<u16>) {
    let [a, b] = v.map_or([None, None], |v| v.to_be_bytes().map(Some));
    p.r[h] = calc(a);
    p.r[l] = calc(b);
}

fn rp(i: u8) -> (usize, usize) {
    match i & 3 {
        0 => (0, 1),
        1 => (2, 3),
        _ => (RH, RL),
    }
}

fn get_rr(p: &Path, i: u8) -> Option<u16> {
    if i & 3 == 3 {
        match p.sp {
            Sp::Abs(s) => Some(s),
            _ => None,
        }
    } else {
        let (h, l) = rp(i);
        pair(p, h, l)
    }
}

fn flags_byte(p: &Path) -> Option<u8> {
    let b = |f: Option<bool>, s: u8| f.map(|f| u8::from(f) << s);
    Some(b(p.z, 7)? | b(p.n, 6)? | b(p.h, 5)? | b(p.c, 4)?)
}

fn cond(p: &Path, cc: u8) -> Option<bool> {
    match cc & 3 {
        0 => p.z.map(|z| !z),
        1 => p.z,
        2 => p.c.map(|c| !c),
        _ => p.c,
    }
}

fn alu(p: &mut Path, op: u8, x: Option<u8>, same: bool) {
    let a = p.r[RA].v;
    if same && matches!(op, 2 | 5 | 7) {
        if op != 7 {
            p.r[RA] = calc(Some(0));
        }
        (p.z, p.n, p.h, p.c) = (Some(true), Some(op != 5), Some(false), Some(false));
        return;
    }
    let (r, n, h, c) = match op {
        0 | 1 | 2 | 3 | 7 => {
            let sub = matches!(op, 2 | 3 | 7);
            let cin = if matches!(op, 1 | 3) {
                p.c
            } else {
                Some(false)
            };
            match (a, x, cin) {
                (Some(a), Some(x), Some(ci)) => {
                    let ci = u8::from(ci);
                    if sub {
                        let r = a.wrapping_sub(x).wrapping_sub(ci);
                        let h = (a & 15) < (x & 15) + ci;
                        let c = u16::from(a) < u16::from(x) + u16::from(ci);
                        (Some(r), true, Some(h), Some(c))
                    } else {
                        let r = a.wrapping_add(x).wrapping_add(ci);
                        let h = (a & 15) + (x & 15) + ci > 15;
                        let c = u16::from(a) + u16::from(x) + u16::from(ci) > 255;
                        (Some(r), false, Some(h), Some(c))
                    }
                }
                _ => (None, sub, None, None),
            }
        }
        4 => {
            let r = match (a, x) {
                (Some(a), Some(x)) => Some(a & x),
                (Some(0), _) | (_, Some(0)) => Some(0),
                _ => None,
            };
            (r, false, Some(true), Some(false))
        }
        5 => (
            a.zip(x).map(|(a, x)| a ^ x),
            false,
            Some(false),
            Some(false),
        ),
        _ => {
            let r = match (a, x) {
                (Some(a), Some(x)) => Some(a | x),
                (Some(0xFF), _) | (_, Some(0xFF)) => Some(0xFF),
                _ => None,
            };
            (r, false, Some(false), Some(false))
        }
    };
    p.z = r.map(|r| r == 0);
    (p.n, p.h, p.c) = (Some(n), h, c);
    if op != 7 {
        p.r[RA] = calc(r);
    }
}

fn cb_op(p: &mut Path, op: u8, v: Option<u8>) -> Option<Option<u8>> {
    let b = (op >> 3) & 7;
    match op >> 6 {
        1 => {
            p.z = v.map(|v| v & (1 << b) == 0);
            (p.n, p.h) = (Some(false), Some(true));
            None
        }
        2 => Some(v.map(|v| v & !(1 << b))),
        3 => Some(v.map(|v| v | (1 << b))),
        _ => {
            let c = p.c;
            let (r, co) = match (b, v) {
                (0, Some(v)) => (Some(v.rotate_left(1)), Some(v & 0x80 != 0)),
                (1, Some(v)) => (Some(v.rotate_right(1)), Some(v & 1 != 0)),
                (2, Some(v)) => (c.map(|c| v << 1 | u8::from(c)), Some(v & 0x80 != 0)),
                (3, Some(v)) => (c.map(|c| v >> 1 | u8::from(c) << 7), Some(v & 1 != 0)),
                (4, Some(v)) => (Some(v << 1), Some(v & 0x80 != 0)),
                (5, Some(v)) => (Some(((v as i8) >> 1) as u8), Some(v & 1 != 0)),
                (6, Some(v)) => (Some(v.rotate_left(4)), Some(false)),
                (7, Some(v)) => (Some(v >> 1), Some(v & 1 != 0)),
                (6, None) => (None, Some(false)),
                _ => (None, None),
            };
            p.z = r.map(|r| r == 0);
            (p.n, p.h, p.c) = (Some(false), Some(false), co);
            Some(r)
        }
    }
}

enum Flow {
    Next,
    Halt,
    Ei,
    Jump(Option<u16>),
    Branch(Option<bool>, Option<u16>),
    Call(Option<bool>, Option<u16>),
    Ret(Option<bool>),
    Stop,
}

fn state_hash(p: &Path) -> u64 {
    let mut h = mix(u64::from(p.pc) ^ 0x5151);
    for (i, b) in p.r.iter().enumerate() {
        h = mix(h ^ bhash(*b) << (i % 4));
    }
    let f = |f: Option<bool>| f.map_or(2, u64::from);
    h = mix(h ^ f(p.z) ^ f(p.n) << 2 ^ f(p.h) << 4 ^ f(p.c) << 6);
    let sp = match p.sp {
        Sp::Abs(s) => u64::from(s),
        Sp::Rel(s) => u64::from(s) | 1 << 17,
        Sp::Unknown => 1 << 18,
    };
    h = mix(h ^ sp << 8);
    h = mix(h
        ^ p.lo.map_or(0x000F_FFFF, u64::from)
        ^ p.hi.map_or(0x1FF, u64::from) << 20
        ^ p.cart_selector.map_or(0, |v| u64::from(v) + 1) << 29);
    mix(h ^ p.svbk.map_or(9, u64::from) << 40 ^ p.memh)
}

impl Machine<'_> {
    /// One instruction; `None` when the opcode is not known.
    fn step(&self, p: &mut Path, f: &mut Found) -> Option<Flow> {
        let pc = p.pc;
        let opb = self.read(p, Some(pc));
        if opb.v.is_none()
            && let Some(d) = p
                .dma
                .as_ref()
                .filter(|d| d.elapsed <= DMA_CYCLES + DMA_PHASE && !d.walked)
            && (0..3).any(|i| self.dma_conflicts(d.src, pc.wrapping_add(i)))
        {
            self.conflict(p, f, &d.clone(), pc);
        }
        let op = opb.v?;
        if pc >= 0x8000 && !is_ram(pc) {
            return None;
        }
        let len = if op == 0xCB {
            2
        } else {
            BASE[usize::from(op)].length
        };
        let i1 = self.read(p, Some(pc.wrapping_add(1)));
        let i2 = self.read(p, Some(pc.wrapping_add(2)));
        let imm8 = B {
            v: i1.v,
            s: Src::Imm,
        };
        let imm16 = i1.v.zip(i2.v).map(|(l, h)| u16::from_le_bytes([l, h]));
        let dma = p
            .dma
            .as_ref()
            .filter(|d| d.elapsed <= DMA_CYCLES + DMA_PHASE)
            .cloned();
        if pc >= 0x8000 {
            let key = if op == 0xCB {
                i1.v.map(|c| 0x100 | u16::from(c))
            } else {
                Some(u16::from(op))
            };
            if op == 0x76
                && let Some(v) = i1.v
            {
                let len = if v == 0xCB {
                    2
                } else {
                    u16::from(BASE[usize::from(v)].length)
                };
                let t = norm(pc.wrapping_add(len));
                if is_ram(t) {
                    let b = self.bucket(p, t);
                    f.entries.insert((t, b));
                }
            }
            if let Some(key) = key {
                let class = if opb.s == Src::Rom {
                    RamClass::Copied
                } else {
                    RamClass::Generated
                };
                if key == 0 && class == RamClass::Generated {
                    p.nops += 1;
                    if p.nops > RAN_NOP_RUN {
                        return None;
                    }
                } else {
                    p.nops = 0;
                }
                let e = f.ran.entry((pc, key)).or_insert(class);
                *e = (*e).min(class);
            }
        } else {
            p.nops = 0;
        }
        if let Some(d) = dma
            && !d.walked
            && (0..u16::from(len)).any(|i| self.dma_conflicts(d.src, pc.wrapping_add(i)))
        {
            self.conflict(p, f, &d, pc);
            if let Some(d) = &mut p.dma {
                d.walked = true;
            }
        }
        p.pc = pc.wrapping_add(u16::from(len));
        let next = p.pc;
        let hl = pair(p, RH, RL);
        let x = (op >> 3) & 7;
        let z = op & 7;
        let rd = |m: &Self, p: &Path, r: u8| -> B {
            if r == 6 {
                m.read(p, pair(p, RH, RL))
            } else {
                p.r[usize::from(r)]
            }
        };
        let flow = match op {
            0x00 => Flow::Next,
            0x10 => Flow::Branch(None, Some(pc.wrapping_add(1))),
            0x76 => Flow::Halt,
            0xF3 => {
                p.ime = Some(false);
                Flow::Next
            }
            0xFB => {
                p.ime = Some(true);
                Flow::Ei
            }
            0x40..=0x7F => {
                let v = rd(self, p, z);
                if x == 6 {
                    self.write(p, f, hl, v);
                } else {
                    p.r[usize::from(x)] = v;
                }
                Flow::Next
            }
            0x80..=0xBF => {
                let v = rd(self, p, z).v;
                alu(p, x, v, z == 7);
                Flow::Next
            }
            _ if op & 0xC7 == 0x06 => {
                if x == 6 {
                    self.write(p, f, hl, imm8);
                } else {
                    p.r[usize::from(x)] = imm8;
                }
                Flow::Next
            }
            _ if op & 0xC7 == 0x04 || op & 0xC7 == 0x05 => {
                let v = rd(self, p, x).v;
                let dec = op & 1 == 1;
                let r = v.map(|v| {
                    if dec {
                        v.wrapping_sub(1)
                    } else {
                        v.wrapping_add(1)
                    }
                });
                p.z = r.map(|r| r == 0);
                p.n = Some(dec);
                p.h = v.map(|v| if dec { v & 15 == 0 } else { v & 15 == 15 });
                if x == 6 {
                    self.write(p, f, hl, calc(r));
                } else {
                    p.r[usize::from(x)] = calc(r);
                }
                Flow::Next
            }
            _ if op & 0xCF == 0x01 => {
                let i = op >> 4;
                if i == 3 {
                    p.sp = imm16.map_or(Sp::Unknown, Sp::Abs);
                } else {
                    let (h, l) = rp(i);
                    p.r[h] = B { v: i2.v, s: imm8.s };
                    p.r[l] = imm8;
                }
                Flow::Next
            }
            _ if op & 0xCF == 0x03 || op & 0xCF == 0x0B => {
                let i = op >> 4;
                let d: u16 = if op & 8 != 0 { 0xFFFF } else { 1 };
                if i == 3 {
                    p.sp = match p.sp {
                        Sp::Abs(s) => Sp::Abs(s.wrapping_add(d)),
                        Sp::Rel(s) => Sp::Rel(s.wrapping_add(d)),
                        Sp::Unknown => Sp::Unknown,
                    };
                } else {
                    let (h, l) = rp(i);
                    let lo = p.r[l].v;
                    match (pair(p, h, l), lo) {
                        (Some(v), _) => set_pair(p, h, l, Some(v.wrapping_add(d))),
                        (None, Some(lo)) if (d == 1 && lo != 0xFF) || (d != 1 && lo != 0) => {
                            p.r[l] = calc(Some(lo.wrapping_add(d as u8)));
                        }
                        _ => set_pair(p, h, l, None),
                    }
                }
                Flow::Next
            }
            _ if op & 0xCF == 0x09 => {
                let r = get_rr(p, op >> 4);
                match (hl, r) {
                    (Some(a), Some(b)) => {
                        let (s, c) = a.overflowing_add(b);
                        p.h = Some((a & 0xFFF) + (b & 0xFFF) > 0xFFF);
                        p.c = Some(c);
                        set_pair(p, RH, RL, Some(s));
                    }
                    _ => {
                        (p.h, p.c) = (None, None);
                        set_pair(p, RH, RL, None);
                    }
                }
                p.n = Some(false);
                Flow::Next
            }
            0x02 | 0x12 => {
                let (h, l) = rp(op >> 4);
                let a = pair(p, h, l);
                let v = p.r[RA];
                self.write(p, f, a, v);
                Flow::Next
            }
            0x0A | 0x1A => {
                let (h, l) = rp(op >> 4);
                p.r[RA] = self.read(p, pair(p, h, l));
                Flow::Next
            }
            0x22 | 0x32 | 0x2A | 0x3A => {
                if op & 8 != 0 {
                    p.r[RA] = self.read(p, hl);
                } else {
                    let v = p.r[RA];
                    self.write(p, f, hl, v);
                }
                let d: u16 = if op & 0x10 != 0 { 0xFFFF } else { 1 };
                set_pair(p, RH, RL, hl.map(|a| a.wrapping_add(d)));
                Flow::Next
            }
            0x07 | 0x0F | 0x17 | 0x1F => {
                let v = p.r[RA].v;
                let r = cb_op(p, x << 3, v).flatten();
                p.r[RA] = calc(r);
                p.z = Some(false);
                Flow::Next
            }
            0x27 => {
                let r = match (p.r[RA].v, p.n, p.h, p.c) {
                    (Some(a), Some(n), Some(h), Some(c)) => {
                        let mut adj = 0u8;
                        let mut cy = c;
                        if h || (!n && a & 15 > 9) {
                            adj |= 6;
                        }
                        if c || (!n && a > 0x99) {
                            adj |= 0x60;
                            cy = true;
                        }
                        let r = if n {
                            a.wrapping_sub(adj)
                        } else {
                            a.wrapping_add(adj)
                        };
                        p.c = Some(cy);
                        Some(r)
                    }
                    _ => {
                        p.c = None;
                        None
                    }
                };
                p.z = r.map(|r| r == 0);
                p.h = Some(false);
                p.r[RA] = calc(r);
                Flow::Next
            }
            0x2F => {
                p.r[RA] = calc(p.r[RA].v.map(|a| !a));
                (p.n, p.h) = (Some(true), Some(true));
                Flow::Next
            }
            0x37 | 0x3F => {
                p.c = if op == 0x37 {
                    Some(true)
                } else {
                    p.c.map(|c| !c)
                };
                (p.n, p.h) = (Some(false), Some(false));
                Flow::Next
            }
            0x08 => {
                let (lo, hi) = match p.sp {
                    Sp::Abs(s) => {
                        let [h, l] = s.to_be_bytes();
                        (calc(Some(l)), calc(Some(h)))
                    }
                    _ => (U, U),
                };
                self.write(p, f, imm16, lo);
                self.write(p, f, imm16.map(|a| a.wrapping_add(1)), hi);
                Flow::Next
            }
            0x18 => Flow::Jump(i1.v.map(|o| next.wrapping_add_signed(i16::from(o as i8)))),
            0x20 | 0x28 | 0x30 | 0x38 => Flow::Branch(
                cond(p, x - 4),
                i1.v.map(|o| next.wrapping_add_signed(i16::from(o as i8))),
            ),
            0xC3 => Flow::Jump(imm16),
            0xC2 | 0xCA | 0xD2 | 0xDA => Flow::Branch(cond(p, x), imm16),
            0xCD => Flow::Call(Some(true), imm16),
            0xC4 | 0xCC | 0xD4 | 0xDC => Flow::Call(cond(p, x), imm16),
            _ if op & 0xC7 == 0xC7 => Flow::Call(Some(true), Some(u16::from(op & 0x38))),
            0xC9 => Flow::Ret(Some(true)),
            0xD9 => {
                p.ime = Some(true);
                Flow::Ret(Some(true))
            }
            0xC0 | 0xC8 | 0xD0 | 0xD8 => Flow::Ret(cond(p, x)),
            0xE9 => Flow::Jump(hl),
            _ if op & 0xCF == 0xC5 => {
                let i = (op >> 4) & 3;
                let (h, l) = if i == 3 {
                    (p.r[RA], calc(flags_byte(p)))
                } else {
                    let (h, l) = rp(i);
                    (p.r[h], p.r[l])
                };
                self.push(p, f, h, l);
                Flow::Next
            }
            _ if op & 0xCF == 0xC1 => {
                let i = (op >> 4) & 3;
                let (h, l) = self.pop(p);
                if i == 3 {
                    p.r[RA] = h;
                    let fl = |s: u8| l.v.map(|v| v & (1 << s) != 0);
                    (p.z, p.n, p.h, p.c) = (fl(7), fl(6), fl(5), fl(4));
                } else {
                    let (rh, rl) = rp(i);
                    p.r[rh] = h;
                    p.r[rl] = l;
                }
                Flow::Next
            }
            _ if op & 0xC7 == 0xC6 => {
                alu(p, x, imm8.v, false);
                Flow::Next
            }
            0xE0 | 0xF0 | 0xE2 | 0xF2 | 0xEA | 0xFA => {
                let a = match op {
                    0xE0 | 0xF0 => i1.v.map(|o| 0xFF00 | u16::from(o)),
                    0xE2 | 0xF2 => p.r[1].v.map(|o| 0xFF00 | u16::from(o)),
                    _ => imm16,
                };
                if op & 0x10 != 0 {
                    p.r[RA] = self.read(p, a);
                } else {
                    let v = p.r[RA];
                    self.write(p, f, a, v);
                }
                Flow::Next
            }
            0xE8 | 0xF8 => {
                let e = i1.v.map(|o| o as i8);
                let r = match (p.sp, e) {
                    (Sp::Abs(s), Some(e)) => {
                        let u = u16::from(e as u8);
                        p.h = Some((s & 15) + (u & 15) > 15);
                        p.c = Some((s & 255) + (u & 255) > 255);
                        Sp::Abs(s.wrapping_add_signed(i16::from(e)))
                    }
                    (Sp::Rel(s), Some(e)) => {
                        (p.h, p.c) = (None, None);
                        Sp::Rel(s.wrapping_add_signed(i16::from(e)))
                    }
                    _ => {
                        (p.h, p.c) = (None, None);
                        Sp::Unknown
                    }
                };
                (p.z, p.n) = (Some(false), Some(false));
                if op == 0xE8 {
                    p.sp = r;
                } else {
                    let v = match r {
                        Sp::Abs(s) => Some(s),
                        _ => None,
                    };
                    set_pair(p, RH, RL, v);
                }
                Flow::Next
            }
            0xF9 => {
                p.sp = hl.map_or(Sp::Unknown, Sp::Abs);
                Flow::Next
            }
            0xCB => {
                let c = i1.v?;
                let r = c & 7;
                let v = rd(self, p, r).v;
                if let Some(out) = cb_op(p, c, v) {
                    if r == 6 {
                        self.write(p, f, hl, calc(out));
                    } else {
                        p.r[usize::from(r)] = calc(out);
                    }
                }
                Flow::Next
            }
            _ => Flow::Stop,
        };
        Some(flow)
    }

    /// Calls `t` from `p.pc`, which the callee returns to.
    fn call(&self, p: &mut Path, f: &mut Found, t: u16, resumable: bool) {
        if p.frames.len() >= MAX_FRAMES {
            return;
        }
        p.frames.push(Frame {
            r: p.r,
            ret: p.pc,
            sp: p.sp,
            lo: p.lo,
            hi: p.hi,
            cart_selector: p.cart_selector,
            svbk: p.svbk,
            at: p.steps,
            resumable,
        });
        let [h, l] = p.pc.to_be_bytes();
        self.push(p, f, calc(Some(h)), calc(Some(l)));
        p.pc = t;
    }

    /// Forgets the registers that change in one more round of the loop
    /// from `t` that `p` left at `p.pc` on a condition it did not know:
    /// the round that left it is only one of the rounds it may have run,
    /// so a count it kept is not known. A round that leaves the loop's
    /// bytes, or does not get back within [`WIDEN_STEPS`], changes nothing.
    fn widen(&self, p: &mut Path, t: u16) {
        let exit = p.pc;
        let mut q = p.clone();
        q.pc = t;
        q.dma = None;
        let mut scratch = Found::default();
        let mut back = false;
        for _ in 0..WIDEN_STEPS {
            if !(t..exit).contains(&q.pc) {
                return;
            }
            match self.step(&mut q, &mut scratch) {
                Some(Flow::Next | Flow::Branch(Some(false) | None, _)) => {}
                Some(Flow::Branch(Some(true), Some(b))) => q.pc = b,
                _ => return,
            }
            if q.pc == exit || q.pc == t {
                back = true;
                break;
            }
        }
        if !back {
            return;
        }
        for (r, n) in p.r.iter_mut().zip(q.r) {
            if r.v != n.v {
                *r = U;
            }
        }
    }

    /// The return addresses a return may take besides the one memory
    /// holds, when it pops from OAM while an OAM DMA may hold it, as OAM
    /// then reads `$FF`.
    fn oam_returns(&self, p: &Path) -> Vec<u16> {
        let Sp::Abs(s) = p.sp else {
            return Vec::new();
        };
        let busy = p
            .dma
            .as_ref()
            .is_some_and(|d| d.elapsed <= DMA_CYCLES + DMA_PHASE);
        let hi = s.wrapping_add(1);
        if !busy || !(is_oam(s) || is_oam(hi)) {
            return Vec::new();
        }
        let byte = |a: u16| {
            let mem = self.read(p, Some(a)).v;
            let mut v: Vec<u8> = mem.into_iter().collect();
            if is_oam(a) && mem != Some(0xFF) {
                v.push(0xFF);
            }
            (mem, v)
        };
        let ((ml, ls), (mh, hs)) = (byte(s), byte(hi));
        let mut out = Vec::new();
        for &l in &ls {
            for &h in &hs {
                if (Some(l), Some(h)) != (ml, mh) {
                    out.push(u16::from_le_bytes([l, h]));
                }
            }
        }
        out
    }

    fn enter(&self, p: &Path, f: &mut Found, from: u16, to: u16) {
        if from < 0x8000 && to >= 0x8000 && is_ram(to) && self.read(p, Some(from)).v != Some(0xE9) {
            f.entries.insert((norm(to), self.bucket(p, norm(to))));
        }
    }

    fn run_root(&self, start: Path, f: &mut Found) {
        let mut seen: FxSet<u64> = FxSet::default();
        let mut work = std::collections::VecDeque::from([start]);
        let mut forks = 0u32;
        let fork = |p: &Path| {
            let mut q = p.clone();
            q.limit = q.steps.saturating_add(FORK_STEPS);
            q.main = false;
            q.launch = None;
            q
        };
        let mut launches = 0usize;
        let mut promoted = 0usize;
        let again = |seen: &mut FxSet<u64>, p: &Path| {
            if seen.len() >= MAX_SEEN {
                seen.clear();
            }
            !seen.insert(state_hash(p))
        };
        let queue = |work: &mut std::collections::VecDeque<Path>, q: Path| {
            if work.len() >= MAX_PENDING {
                work.pop_front();
            }
            work.push_back(q);
        };
        while let Some(mut p) = work.pop_back() {
            let mut stuck = false;
            loop {
                if p.steps >= p.limit
                    || p.launch
                        .as_ref()
                        .is_some_and(|l| p.steps - l.start >= LAUNCH_STEPS)
                    || (!p.main && forks >= FORKS_STEPS)
                {
                    break;
                }
                if p.frames
                    .last()
                    .is_some_and(|fr| p.steps - fr.at > CALL_STEPS)
                    && !p.resume()
                {
                    break;
                }
                if !self.decoded(&p) {
                    if p.resume() {
                        continue;
                    }
                    break;
                }
                if !p.main {
                    forks += 1;
                }
                p.steps += 1;
                let pc = p.pc;
                let op = self.read(&p, Some(pc)).v;
                let ime = p.ime == Some(true);
                let cb = self.read(&p, Some(pc.wrapping_add(1))).v;
                let Some(flow) = self.step(&mut p, f) else {
                    if p.resume() {
                        continue;
                    }
                    break;
                };
                if p.dma.is_some()
                    && let Some(op) = op
                {
                    let c = if op == 0xCB {
                        cb.map_or(2, |c| CB[usize::from(c)].cycles.not_taken)
                    } else {
                        BASE[usize::from(op)].cycles.not_taken
                    };
                    let t = BASE[usize::from(op)].cycles.taken;
                    let (cost, miss) = match flow {
                        Flow::Branch(Some(true), _)
                        | Flow::Call(Some(true), _)
                        | Flow::Ret(Some(true)) => (t, 0),
                        Flow::Branch(None, _) | Flow::Call(None, _) | Flow::Ret(None) => {
                            (c, i32::from(t - c))
                        }
                        Flow::Halt => (c, DMA_SLACK + 1),
                        _ => (c, 0),
                    };
                    if let Some(d) = &mut p.dma {
                        if d.fresh {
                            d.fresh = false;
                        } else {
                            d.elapsed += i32::from(cost.max(1));
                            d.slack += miss;
                        }
                    }
                }
                let goto = |p: &mut Path, t: u16, f: &mut Found| {
                    self.enter(p, f, pc, t);
                    p.pc = t;
                };
                let jumped = |p: &mut Path, t: u16, f: &mut Found| {
                    if pc < 0x8000
                        && is_ram(t)
                        && p.main
                        && p.launch.is_none()
                        && p.launched < MAX_LAUNCHES
                    {
                        p.launched += 1;
                        p.launch = Some(Launch {
                            exits: self.image(p, f, t),
                            start: p.steps,
                            limit: p.limit,
                        });
                        p.limit = p.limit.saturating_add(LAUNCH_STEPS);
                    } else if pc >= 0x8000 && t < 0x8000 {
                        if let Some(l) = p.launch.take() {
                            p.limit = l.limit.saturating_add(p.steps - l.start);
                        }
                        p.free = true;
                    }
                };
                let dead = match flow {
                    Flow::Next | Flow::Branch(Some(false), _) => false,
                    Flow::Halt | Flow::Ei => {
                        let ie = p.ie.unwrap_or(0) & 0x1F;
                        let sure = p.ime == Some(true);
                        if p.ime != Some(false) && ie != 0 && !(ime && matches!(flow, Flow::Ei)) {
                            if sure && matches!(flow, Flow::Ei) {
                                queue(&mut work, fork(&p));
                            }
                            let vectors = (0..5u16).filter(|i| ie & (1 << i) != 0);
                            for (k, v) in vectors.map(|i| 0x40 + 8 * i).enumerate() {
                                if sure && k == 0 {
                                    p.ime = Some(false);
                                    self.call(&mut p, f, v, true);
                                } else {
                                    let mut q = fork(&p);
                                    q.ime = Some(false);
                                    self.call(&mut q, f, v, true);
                                    queue(&mut work, q);
                                }
                            }
                        }
                        false
                    }
                    Flow::Stop | Flow::Jump(None) | Flow::Branch(Some(true), None) => true,
                    Flow::Jump(Some(t)) | Flow::Branch(Some(true), Some(t)) => {
                        goto(&mut p, t, f);
                        jumped(&mut p, t, f);
                        if t <= pc && again(&mut seen, &p) {
                            stuck = t == pc
                                && (p.ime == Some(false) || p.ie.is_some_and(|ie| ie & 0x1F == 0));
                            break;
                        }
                        false
                    }
                    Flow::Branch(None, t) => {
                        if again(&mut seen, &p) {
                            break;
                        }
                        if let Some(t) = t.filter(|&t| t <= pc) {
                            self.widen(&mut p, t);
                        }
                        if let Some(t) = t {
                            let mut q = fork(&p);
                            q.ram_fork = is_ram(pc);
                            goto(&mut q, t, f);
                            queue(&mut work, q);
                        }
                        false
                    }
                    Flow::Call(c, t) => {
                        if c.is_none() {
                            if again(&mut seen, &p) {
                                break;
                            }
                            queue(&mut work, fork(&p));
                        }
                        if c == Some(false) {
                            continue;
                        }
                        match t {
                            Some(t) if p.frames.len() < MAX_FRAMES => {
                                self.enter(&p, f, pc, t);
                                self.call(&mut p, f, t, op.is_some_and(|o| o & 0xC7 != 0xC7));
                                false
                            }
                            _ => {
                                p.r = [U; 8];
                                (p.z, p.n, p.h, p.c) = (None, None, None, None);
                                false
                            }
                        }
                    }
                    Flow::Ret(c) => {
                        if c == Some(false) {
                            continue;
                        }
                        if c.is_none() {
                            if again(&mut seen, &p) {
                                break;
                            }
                            queue(&mut work, fork(&p));
                        }
                        let alts = self.oam_returns(&p);
                        let (h, l) = self.pop(&mut p);
                        for t in alts {
                            let mut q = fork(&p);
                            self.enter(&q, f, pc, t);
                            if t < 0x8000 {
                                if let Some(bank) = if t < 0x4000 {
                                    Some(0)
                                } else {
                                    self.bank(&q, t)
                                } {
                                    f.roots.insert(Loc { bank, addr: t });
                                }
                                if pc >= 0x8000 {
                                    q.free = true;
                                }
                            }
                            q.pc = t;
                            queue(&mut work, q);
                        }
                        match h.v.zip(l.v).map(|(h, l)| u16::from_be_bytes([h, l])) {
                            Some(t) => {
                                let popped = |fr: &Frame| match (fr.sp, p.sp) {
                                    (Sp::Abs(a), Sp::Abs(b)) | (Sp::Rel(a), Sp::Rel(b)) => {
                                        b.wrapping_sub(a) < 0x8000
                                    }
                                    _ => fr.ret == t,
                                };
                                let keep = p
                                    .frames
                                    .iter()
                                    .rposition(|fr| !popped(fr))
                                    .map_or(0, |i| i + 1);
                                if let Some(fr) = p.frames.get(keep).copied() {
                                    if fr.ret == t
                                        && (0x4000..0x8000).contains(&t)
                                        && self.bank(&p, t).is_none()
                                        && !self.model.split_rom()
                                    {
                                        p.lo = fr.lo;
                                        p.hi = fr.hi;
                                        p.cart_selector = fr.cart_selector;
                                    }
                                    p.frames.truncate(keep);
                                }
                                if let Some(fr) = p.frames.last_mut() {
                                    fr.at = p.steps;
                                }
                                if pc >= 0x8000 && t < 0x8000 {
                                    if let Some(l) = p.launch.take() {
                                        p.limit = l.limit.saturating_add(p.steps - l.start);
                                    }
                                    p.free = true;
                                }
                                p.pc = t;
                                false
                            }
                            None => true,
                        }
                    }
                };
                if dead && !p.resume() {
                    break;
                }
            }
            if p.main && p.launch.is_none() && p.steps < p.limit {
                let next = if stuck {
                    promoted += 1;
                    work.len()
                        .checked_sub(1)
                        .filter(|_| promoted <= MAX_PROMOTIONS)
                } else {
                    work.iter().rposition(|q| q.ram_fork)
                };
                if let Some(mut q) = next.and_then(|i| work.remove(i)) {
                    q.limit = q.steps.saturating_add(p.limit - p.steps);
                    q.main = true;
                    q.ram_fork = false;
                    work.push_back(q);
                }
            }
            if let Some(l) = p
                .launch
                .take()
                .filter(|_| p.main && launches < MAX_LAUNCHES)
            {
                launches += 1;
                for t in l.exits {
                    let mut q = p.clone();
                    q.r = [U; 8];
                    (q.z, q.n, q.h, q.c) = (None, None, None, None);
                    q.sp = Sp::Unknown;
                    q.pc = t;
                    q.limit = l.limit.saturating_add(p.steps - l.start);
                    q.frames.clear();
                    q.free = true;
                    q.launch = None;
                    work.push_back(q);
                }
            }
        }
    }

    /// Decodes the code `p` holds in RAM from `entry` through its known
    /// bytes, adds its instructions to `f`, and gives the ROM targets of
    /// its jumps.
    fn image(&self, p: &Path, f: &mut Found, entry: u16) -> Vec<u16> {
        let mut out = BTreeSet::new();
        let mut done: FxSet<u16> = FxSet::default();
        let mut todo = vec![(entry, 0u32)];
        while let Some((a, nops)) = todo.pop() {
            if !is_ram(a) || done.len() >= MAX_PER_ENTRY || !done.insert(a) {
                continue;
            }
            let b = |o: u16| self.read(p, Some(a.wrapping_add(o))).v;
            let opb = self.read(p, Some(a));
            let Some(op) = opb.v else { continue };
            let (len, key) = if op == 0xCB {
                let Some(c) = b(1) else { continue };
                (2, 0x100 | u16::from(c))
            } else {
                (u16::from(BASE[usize::from(op)].length), u16::from(op))
            };
            let class = if opb.s == Src::Rom {
                RamClass::Copied
            } else {
                RamClass::Generated
            };
            let run = if key == 0 { nops + 1 } else { 0 };
            let most = if class == RamClass::Generated {
                RAN_NOP_RUN
            } else {
                COPIED_NOP_RUN
            };
            if run > most {
                continue;
            }
            let e = f.ran.entry((a, key)).or_insert(class);
            *e = (*e).min(class);
            let next = a.wrapping_add(len);
            let abs = b(1).zip(b(2)).map(|(l, h)| u16::from_le_bytes([l, h]));
            let rel = b(1).map(|o| next.wrapping_add_signed(i16::from(o as i8)));
            let (target, falls) = match op {
                0x18 => (rel, false),
                0x20 | 0x28 | 0x30 | 0x38 => (rel, true),
                0xC3 => (abs, false),
                0xC2 | 0xCA | 0xD2 | 0xDA | 0xC4 | 0xCC | 0xD4 | 0xDC | 0xCD => (abs, true),
                0xC9 | 0xD9 | 0xE9 | 0xD3 | 0xDB | 0xDD | 0xE3 | 0xE4 | 0xEB | 0xEC | 0xED
                | 0xF4 | 0xFC | 0xFD => (None, false),
                _ => (None, true),
            };
            if let Some(t) = target {
                if is_ram(t) {
                    todo.push((t, 0));
                } else if t < 0x8000 && matches!(op, 0xC2 | 0xC3 | 0xCA | 0xD2 | 0xDA) {
                    out.insert(t);
                }
            }
            if falls {
                todo.push((next, run));
            }
        }
        out.into_iter().collect()
    }

    fn start(&self, at: Loc) -> Path {
        let mut cart_selector = None;
        let (lo, hi) = if at.is_window() && self.model.split_rom() {
            let shift = BankModel::mbc6_window_shift(at.addr);
            cart_selector = Some(1 << shift);
            if shift == 0 {
                (Some(at.bank), None)
            } else {
                (None, u8::try_from(at.bank).ok())
            }
        } else if at.is_window() {
            let (lo, hi) = self.model.split(at.bank);
            (Some(lo), Some(hi))
        } else if at.addr == 0x100 {
            cart_selector = u8::try_from(self.model.reset_selector()).ok();
            let (lo, hi) = self.model.reset();
            (Some(lo), Some(hi))
        } else {
            (None, None)
        };
        Path {
            r: [U; 8],
            z: None,
            n: None,
            h: None,
            c: None,
            sp: Sp::Rel(0),
            pc: at.addr,
            lo,
            hi,
            cart_selector,
            svbk: None,
            mem: Mem::default(),
            memh: 0,
            steps: 0,
            limit: ROOT_STEPS,
            frames: Vec::new(),
            ie: None,
            ime: None,
            main: true,
            free: false,
            launch: None,
            nops: 0,
            ram_fork: false,
            launched: 0,
            dma: None,
            hdma: [None; 4],
        }
    }
}

/// The instructions `rom` will run from RAM: every function in `roots` is
/// run as the module documentation says, and the code is decoded from the
/// RAM transfer targets in `targets` and those the runs reached. An
/// instruction in VRAM or OAM may also fetch `$FF`, as the PPU locks them
/// in some modes, so `RST $38` is predicted there too, and on a colour
/// cartridge an instruction in VRAM may fetch the 0 the boot ROM cleared it
/// to, before a store or DMA reached it. A `HALT` or `STOP` at the window's
/// last address, after which the CPU may fetch whatever the bus holds at
/// `$8000`, gets every opcode there. A target among the
/// I/O registers, whose values the analysis does not know (a test runs
/// the timer's as code), gets every opcode at it and the
/// [`IO_RUN`]` - 1` addresses after it. A path
/// ends at a ROM location that is not in `code`, the instructions the
/// analysis decoded, nor in the fixed region or a bank of `whole`, the
/// banks lifted at every address, as it has gone astray.
#[must_use]
pub(crate) fn predict(
    rom: &[u8],
    model: &BankModel,
    roots: &[Loc],
    code: &FxSet<Loc>,
    whole: &BTreeSet<u16>,
    targets: &[u16],
) -> RamOps {
    let m = Machine {
        rom,
        model,
        cgb: rom.get(0x143).is_some_and(|c| c & 0x80 != 0),
        nibbles: model.kind() == Some(relift_gb_formats::MapperKind::Mbc2),
        code,
        whole,
    };
    let next = std::sync::atomic::AtomicUsize::new(0);
    let mut found = relift_proc::workers::run(relift_proc::workers::jobs().min(8), || {
        let mut f = Found::default();
        while let Some(&r) = roots.get(next.fetch_add(1, std::sync::atomic::Ordering::Relaxed)) {
            m.run_root(m.start(r), &mut f);
            if r.addr == 0x100 && r.bank == 0 {
                let mut p = m.start(r);
                p.r[RA] = calc(Some(if m.cgb { 0x11 } else { 0x01 }));
                m.run_root(p, &mut f);
            }
        }
        f
    })
    .into_iter()
    .fold(Found::default(), |mut all, f| {
        all.join(f);
        all
    });
    let mut walked = Found::default();
    for w in std::mem::take(&mut found.walks) {
        m.walk(&w, &found.stores, &mut walked);
    }
    found.join(walked);
    let mut entries: BTreeSet<(u16, u8)> = found.entries.iter().copied().collect();
    for &t in targets {
        let t = norm(t);
        if is_ram(t) && !entries.iter().any(|e| e.0 == t) {
            entries.insert((t, UNKNOWN_BANK));
        }
    }
    let called = called(&found.stores, m.cgb);
    entries.extend(called);
    let mut ran: FxMap<u16, Vec<u16>> = FxMap::default();
    for &(a, k) in found.ran.keys() {
        ran.entry(norm(a)).or_default().push(k);
    }
    let mut ops = decode(&found.stores, &entries, m.cgb, &ran);
    let cleared = boot_sleds(&found.stores, &entries, &ops.ops, m.cgb);
    let mut all: BTreeMap<(u16, u16), RamClass> =
        ops.ops.iter().map(|o| ((o.addr, o.key), o.class)).collect();
    for (&k, &c) in &found.ran {
        all.entry(k).or_insert(c);
    }
    let edge = code
        .iter()
        .any(|l| l.addr == 0x7FFF && m.rom_at(*l).is_some_and(|b| b == 0x76 || b == 0x10));
    if edge {
        for k in 0..0x200 {
            all.entry((0x8000, k)).or_insert(RamClass::Generated);
        }
    }
    let vram: BTreeSet<u16> = all
        .keys()
        .map(|&(a, _)| a)
        .filter(|a| (0x8000..0xA000).contains(a))
        .collect();
    if m.cgb {
        for &a in &vram {
            all.entry((a, 0x00)).or_insert(RamClass::Generated);
        }
    }
    let locked: BTreeSet<u16> = all
        .keys()
        .map(|&(a, _)| a)
        .filter(|&a| (0x8000..0xA000).contains(&a) || is_oam(a))
        .collect();
    if !locked.is_empty() {
        found.roots.insert(Loc::fixed(0x38));
    }
    for a in locked {
        all.entry((a, 0xFF)).or_insert(RamClass::Generated);
    }
    if cleared.iter().any(|&(_, e)| e == 0xA000) {
        all.entry((0xA000, 0xFF)).or_insert(RamClass::Generated);
        found.roots.insert(Loc::fixed(0x38));
    }
    ops.sleds = cleared;
    ops.unbound = runs(&found.unbound);
    for &t in targets {
        if !(0xFF00..0xFF80).contains(&t) {
            continue;
        }
        for a in t..t.saturating_add(IO_RUN).min(0xFF80) {
            for k in 0..0x200 {
                all.entry((a, k)).or_insert(RamClass::Generated);
            }
        }
    }
    ops.ops = all
        .into_iter()
        .map(|((addr, key), class)| RamOp { addr, key, class })
        .collect();
    ops.live = found
        .live
        .into_iter()
        .collect::<BTreeSet<_>>()
        .into_iter()
        .collect();
    ops.roots = found
        .roots
        .into_iter()
        .collect::<BTreeSet<_>>()
        .into_iter()
        .collect();
    ops.unbounded = found
        .unbounded
        .into_iter()
        .collect::<BTreeSet<_>>()
        .into_iter()
        .collect();
    ops
}

/// The [`RamOps::sleds`] from `entries`: on a colour cartridge, each entry
/// in VRAM that no path stored into and `ops` predicts nothing at runs to
/// the next address a path stored into, or to the end of VRAM.
fn boot_sleds(
    stores: &FxMap<(u16, u8), Cell>,
    entries: &BTreeSet<(u16, u8)>,
    ops: &[RamOp],
    cgb: bool,
) -> Vec<(u16, u16)> {
    if !cgb {
        return Vec::new();
    }
    let stored: BTreeSet<u16> = stores
        .keys()
        .map(|&(a, _)| a)
        .filter(|a| (0x8000..0xA000).contains(a))
        .collect();
    let mut out: Vec<(u16, u16)> = Vec::new();
    for &(a, _) in entries {
        if !(0x8000..0xA000).contains(&a) || stored.contains(&a) || ops.iter().any(|o| o.addr == a)
        {
            continue;
        }
        let end = stored.range(a..).next().copied().unwrap_or(0xA000);
        if !out.iter().any(|&(s, e)| (s..e).contains(&a)) {
            out.push((a, end));
        }
    }
    out.sort_unstable();
    out
}

/// The RAM targets of calls and jumps copied to RAM: an address whose value
/// set holds a call or jump opcode read from ROM, followed by two addresses
/// with one value each, read from ROM, that name a RAM address holding a
/// byte read from ROM.
fn called(stores: &FxMap<(u16, u8), Cell>, cgb: bool) -> Vec<(u16, u8)> {
    let mut out = Vec::new();
    for (&(a, bucket), c) in stores {
        if !c.values().any(|v| {
            matches!(
                v,
                0xC2 | 0xC3 | 0xC4 | 0xCA | 0xCC | 0xCD | 0xD2 | 0xD4 | 0xDA | 0xDC
            ) && c.class(v) == RamClass::Copied
        }) {
            continue;
        }
        let one = |o: u16| {
            let c = cell_at(stores, a.wrapping_add(o), bucket, cgb);
            let v = c.values().next()?;
            (c.count() == 1 && c.class(v) == RamClass::Copied).then_some(v)
        };
        let (Some(l), Some(h)) = (one(1), one(2)) else {
            continue;
        };
        let t = norm(u16::from_be_bytes([h, l]));
        let target = cell_at(stores, t, bucket, cgb);
        if is_ram(t) && target.values().any(|v| target.class(v) == RamClass::Copied) {
            out.push((t, bucket));
        }
    }
    out
}

fn cell_at(stores: &FxMap<(u16, u8), Cell>, a: u16, bucket: u8, cgb: bool) -> Cell {
    let a = norm(a);
    let mut c = Cell::default();
    let get = |b: u8, c: &mut Cell| {
        if let Some(x) = stores.get(&(a, b)) {
            c.join(x);
        }
    };
    if !banked(a) {
        get(0, &mut c);
    } else if !cgb {
        get(1, &mut c);
    } else if bucket == UNKNOWN_BANK {
        for b in 1..=UNKNOWN_BANK {
            get(b, &mut c);
        }
    } else {
        get(bucket, &mut c);
        get(UNKNOWN_BANK, &mut c);
    }
    c
}

fn decode(
    stores: &FxMap<(u16, u8), Cell>,
    entries: &BTreeSet<(u16, u8)>,
    cgb: bool,
    ran: &FxMap<u16, Vec<u16>>,
) -> RamOps {
    let mut ops: BTreeMap<(u16, u16), RamClass> = BTreeMap::new();
    let mut wide = BTreeSet::new();
    let mut done: FxSet<(u16, u8)> = FxSet::default();
    for &(entry, bucket) in entries {
        if ran.contains_key(&entry) {
            continue;
        }
        let mut todo = vec![(entry, 0u32, false)];
        let mut n = 0usize;
        while let Some((a, nops, guess)) = todo.pop() {
            if n >= MAX_PER_ENTRY || !is_ram(a) {
                continue;
            }
            let cell = cell_at(stores, a, bucket, cgb);
            if cell.count() == 0
                || (guess && cell.values().all(|v| cell.class(v) == RamClass::Generated))
                || !done.insert((a, bucket))
            {
                continue;
            }
            if cell.count() > MAX_KEYS {
                wide.insert(a);
                continue;
            }
            let at = |o: u16| cell_at(stores, a.wrapping_add(o), bucket, cgb);
            let keys: Vec<u16> = match ran.get(&a) {
                Some(k) => k.clone(),
                None => cell.values().map(u16::from).collect(),
            };
            let mut cbs = false;
            for key in keys {
                if key >= 0x100 {
                    if !cbs {
                        cbs = true;
                        todo.push((a.wrapping_add(2), 0, false));
                    }
                    continue;
                }
                let op = key as u8;
                let class = if cell.values().any(|v| v == op) {
                    cell.class(op)
                } else {
                    RamClass::Generated
                };
                if op == 0xCB {
                    let c = at(1);
                    if c.count() > MAX_KEYS {
                        wide.insert(a.wrapping_add(1));
                        continue;
                    }
                    for v in c.values() {
                        n += 1;
                        let k = (a, 0x100 | u16::from(v));
                        ops.entry(k).or_insert(class);
                    }
                    todo.push((a.wrapping_add(2), 0, false));
                    continue;
                }
                n += 1;
                ops.entry((a, u16::from(op))).or_insert(class);
                let len = u16::from(BASE[usize::from(op)].length);
                let next = a.wrapping_add(len);
                let rel = |todo: &mut Vec<(u16, u32, bool)>| {
                    let o = at(1);
                    for v in o.values() {
                        let t = next.wrapping_add_signed(i16::from(v as i8));
                        todo.push((t, 0, o.count() > 1));
                    }
                };
                let abs = |todo: &mut Vec<(u16, u32, bool)>| {
                    let (l, h) = (at(1), at(2));
                    let guess = l.count() * h.count() > 1;
                    if l.count() * h.count() <= MAX_KEYS {
                        for hv in h.values() {
                            for lv in l.values() {
                                todo.push((u16::from_be_bytes([hv, lv]), 0, guess));
                            }
                        }
                    }
                };
                let falls = match op {
                    0x18 => {
                        rel(&mut todo);
                        false
                    }
                    0x20 | 0x28 | 0x30 | 0x38 => {
                        rel(&mut todo);
                        true
                    }
                    0xC3 => {
                        abs(&mut todo);
                        false
                    }
                    0xC2 | 0xCA | 0xD2 | 0xDA | 0xC4 | 0xCC | 0xD4 | 0xDC | 0xCD => {
                        abs(&mut todo);
                        true
                    }
                    0xC9 | 0xD9 | 0xE9 => false,
                    0xD3 | 0xDB | 0xDD | 0xE3 | 0xE4 | 0xEB | 0xEC | 0xED | 0xF4 | 0xFC | 0xFD => {
                        false
                    }
                    _ => true,
                };
                if op == 0x76 {
                    for v in at(1).values() {
                        let len = if v == 0xCB {
                            2
                        } else {
                            u16::from(BASE[usize::from(v)].length)
                        };
                        todo.push((a.wrapping_add(len), 0, true));
                    }
                }
                if falls && (!matches!(op, 0x00 | 0xFF) || cell.count() == 1) {
                    let run = if op == 0 { nops + 1 } else { 0 };
                    let most = if class == RamClass::Generated {
                        NOP_RUN
                    } else {
                        COPIED_NOP_RUN
                    };
                    if run <= most {
                        todo.push((next, run, false));
                    }
                }
            }
        }
    }
    RamOps {
        ops: ops
            .into_iter()
            .map(|((addr, key), class)| RamOp { addr, key, class })
            .collect(),
        entries: entries
            .iter()
            .map(|e| e.0)
            .collect::<BTreeSet<_>>()
            .into_iter()
            .collect(),
        wide: wide.into_iter().collect(),
        live: Vec::new(),
        roots: Vec::new(),
        unbounded: Vec::new(),
        sleds: Vec::new(),
        unbound: Vec::new(),
    }
}

/// The addresses as runs [start, end).
fn runs(addrs: &FxSet<u16>) -> Vec<(u16, u16)> {
    let mut v: Vec<u16> = addrs.iter().copied().collect();
    v.sort_unstable();
    let mut out: Vec<(u16, u16)> = Vec::new();
    for a in v {
        match out.last_mut() {
            Some(r) if r.1 == a => r.1 = a.saturating_add(1),
            _ => out.push((a, a.saturating_add(1))),
        }
    }
    out
}
