//! The differential against MAME's V810 core (`check/oracle/mame`): random
//! states and random words of every encoding of each variant, random
//! words that decode to nothing, and the entry blocks, run once on
//! `v810-step` and once lifted on the IR interpreter; the registers, the
//! PSW, the system registers, the PC, the halt state and every memory write
//! in order must agree, outside the departures `departure` lists. The
//! cycles are not compared with MAME's: relift's are NEC's (see
//! `cpus/v810/timing.tsv`), so the test prints them as a table of
//! departures, each form with MAME's count, relift's and how many cases
//! gave them. With `RELIFT_V810_MUTATE=1` the cycles of the mutated blocks
//! are compared with relift's own unmutated ones instead.
//!
//! It needs the stepper's answers, which `check/oracle/mame/build-step.sh`
//! builds the stepper for; with neither variable set it does nothing. The
//! test writes the cases, the stepper answers them, and the test compares:
//!
//! ```text
//! RELIFT_V810_CASES=cases.txt cargo test -p relift-cpu-v810 --test mame -- --nocapture
//! <cache>/bin/v810-step < cases.txt > mame.txt
//! RELIFT_V810_MAME_OUT=mame.txt cargo test -p relift-cpu-v810 --test mame -- --nocapture
//! ```
//!
//! `RELIFT_V810_N` sets the states per encoding (default 200),
//! `RELIFT_V810_SEED` the seed (default 31); `RELIFT_V810_MUTATE=1` breaks
//! every lifted block (constants, ticks, exit address) and expects the comparison to catch
//! it in at least 95% of the forms.

use std::cell::{Cell, RefCell};
use std::collections::{BTreeMap, HashMap};

use relift_cpu_v810::{
    CACHE, Encoding, Entry, FATAL_STOP, FETCH, HALT, Options, Variant, decode, encodings, entry,
    lift_bytes, regs,
};
use relift_ir::interp::{self, Devices, Error, Fault, GuestMemory, Intrinsics, State};
use relift_ir::{Block, IoMap, Konst, Next, Op};

fn mix(mut x: u64) -> u64 {
    x = x.wrapping_add(0x9e37_79b9_7f4a_7c15);
    x = (x ^ (x >> 30)).wrapping_mul(0xbf58_476d_1ce4_e5b9);
    x = (x ^ (x >> 27)).wrapping_mul(0x94d0_49bb_1331_11eb);
    x ^ (x >> 31)
}

struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u32 {
        self.0 = mix(self.0);
        (self.0 >> 16) as u32
    }

    fn below(&mut self, n: u32) -> u32 {
        self.next() % n
    }
}

/// The sparse memory both sides see: bytes nothing wrote are a hash of the
/// seed and the address.
#[derive(Default)]
struct Mem {
    bytes: HashMap<u32, u8>,
    seed: u64,
    writes: Vec<(u32, u32, u32)>,
}

impl Mem {
    fn get(&self, a: u32) -> u8 {
        match self.bytes.get(&a) {
            Some(b) => *b,
            None => (mix(self.seed ^ (u64::from(a) << 1)) >> 24) as u8,
        }
    }

    fn put(&mut self, a: u32, size: u32, v: u32) {
        for i in 0..size {
            self.bytes.insert(a.wrapping_add(i), (v >> (8 * i)) as u8);
        }
    }
}

struct Shared<'a>(&'a RefCell<Mem>);

impl GuestMemory for Shared<'_> {
    fn read(&mut self, addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        let m = self.0.borrow();
        for (i, b) in buf.iter_mut().enumerate() {
            *b = m.get((addr as u32).wrapping_add(i as u32));
        }
        Ok(())
    }

    fn write(&mut self, addr: u64, data: &[u8]) -> Result<(), Fault> {
        let mut m = self.0.borrow_mut();
        let mut v = 0u32;
        for (i, b) in data.iter().enumerate() {
            m.bytes.insert((addr as u32).wrapping_add(i as u32), *b);
            v |= u32::from(*b) << (8 * i);
        }
        m.writes.push((addr as u32, data.len() as u32, v));
        Ok(())
    }
}

#[derive(Default)]
struct Dev {
    clock: u64,
}

#[derive(Default)]
struct Flags {
    halt: Cell<bool>,
    halted: Cell<bool>,
    fetch: Cell<u64>,
}

impl Devices for Dev {
    fn tick(&mut self, cycles: u64) {
        self.clock += cycles;
    }

    fn map(&self) -> &IoMap {
        static MAP: IoMap = IoMap::memory();
        &MAP
    }

    fn io_read(&mut self, _m: &mut dyn GuestMemory, addr: u64, _b: &mut [u8]) -> Result<(), Fault> {
        Err(Fault {
            addr,
            size: 1,
            write: false,
        })
    }

    fn io_write(&mut self, _m: &mut dyn GuestMemory, addr: u64, _d: &[u8]) -> Result<(), Fault> {
        Err(Fault {
            addr,
            size: 1,
            write: true,
        })
    }

    fn sync(
        &mut self,
        _s: &mut State,
        _m: &mut dyn GuestMemory,
        _n: u64,
    ) -> Result<Option<u64>, Error> {
        Ok(None)
    }
}

struct Calls<'a>(&'a Flags);

impl Intrinsics for Calls<'_> {
    fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, Error> {
        match name {
            FETCH => {
                if let [_, 4, _, chcw] = args
                    && chcw & 2 == 0
                {
                    self.0.fetch.set(self.0.fetch.get() + 2);
                }
            }
            CACHE => {}
            HALT => self.0.halt.set(true),
            FATAL_STOP => self.0.halted.set(true),
            _ => return Err(Error::UnknownIntrinsic(name)),
        }
        Ok(0)
    }
}

/// One case: the variant, the state, the code and the event.
#[derive(Clone, Debug)]
struct Case {
    variant: Variant,
    enc: Option<Encoding>,
    pc: u32,
    sys: [u32; 10],
    r: [u32; 32],
    seed: u64,
    words: [u16; 2],
    event: u32,
    arg: u32,
}

/// What one side ends with.
#[derive(Clone, Debug, PartialEq, Eq)]
struct Out {
    pc: u32,
    sys: [u32; 10],
    r: [u32; 32],
    cycles: u32,
    halt: bool,
    halted: bool,
    writes: Vec<(u32, u32, u32)>,
}

const PSW_MASK: u32 = 0x000F_F3FF;

fn value(rng: &mut Rng) -> u32 {
    match rng.below(8) {
        0 => [
            0,
            1,
            2,
            0x7FFF_FFFF,
            0x8000_0000,
            0xFFFF_FFFF,
            0xFFFF_FFFE,
            31,
            32,
        ][rng.below(9) as usize],
        1 => rng.below(64),
        _ => rng.next(),
    }
}

fn float(rng: &mut Rng) -> u32 {
    let s = rng.next() & 0x8000_0000;
    match rng.below(12) {
        0 => s,
        1 => s | 0x7F80_0000 | rng.below(2),
        2 => s | rng.below(0x80_0000),
        3 => s | ((1 + rng.below(4)) << 23) | (rng.next() & 0x7F_FFFF),
        4 => s | ((250 + rng.below(4)) << 23) | (rng.next() & 0x7F_FFFF),
        5 => (rng.next() as i32 >> rng.below(31)) as f32 as u32,
        6 => s | ((140 + rng.below(25)) << 23) | (rng.next() & 0x7F_FFFF),
        _ => s | ((100 + rng.below(56)) << 23) | (rng.next() & 0x7F_FFFF),
    }
}

fn state(rng: &mut Rng, v: Variant, fp: bool) -> ([u32; 10], [u32; 32]) {
    let mut r = [0u32; 32];
    for x in r.iter_mut().skip(1) {
        *x = if fp && rng.below(4) != 0 {
            float(rng)
        } else {
            value(rng)
        };
    }
    let mut psw = rng.next() & PSW_MASK;
    if rng.below(2) == 0 {
        psw &= !0xC000;
    }
    let sys = [
        psw,
        rng.next() & !1,
        rng.next() & PSW_MASK,
        rng.next() & !1,
        rng.next() & PSW_MASK,
        rng.next(),
        v.pir(),
        0xE0,
        rng.next() & 2,
        rng.next() & !1,
    ];
    (sys, r)
}

fn is_fp(name: &str) -> bool {
    matches!(
        name,
        "CMPF" | "CVTWS" | "CVTSW" | "ADDF" | "SUBF" | "MULF" | "DIVF" | "TRNCSW"
    )
}

fn cases(n: u32, seed: u64) -> Vec<Case> {
    let mut rng = Rng(seed);
    let mut out = Vec::new();
    for v in [Variant::V810, Variant::Nvc] {
        let forms: Vec<_> = encodings(v).collect();
        for (e, name, mask, val, _) in &forms {
            for _ in 0..n {
                let word = (rng.next() & !mask) | val;
                let (mut sys, mut r) = state(&mut rng, v, is_fp(name));
                if matches!(*name, "SEARCH" | "BITOP") && rng.below(2) == 0 {
                    r[28] = rng.below(80);
                    r[29] = rng.next();
                    if rng.below(3) == 0 {
                        r[30] = r[29].wrapping_add((rng.below(3) * 4).wrapping_sub(4));
                    }
                }
                let pc = rng.next() & !1;
                if sys[9] == pc {
                    sys[9] ^= 2;
                }
                out.push(Case {
                    variant: v,
                    enc: Some(*e),
                    pc,
                    sys,
                    r,
                    seed: u64::from(rng.next()),
                    words: [(word >> 16) as u16, word as u16],
                    event: 0,
                    arg: 0,
                });
            }
        }
        let mut bad = 0;
        while bad < 20 * n {
            let word = rng.next();
            if decode(word, v).is_some() {
                continue;
            }
            bad += 1;
            let (sys, r) = state(&mut rng, v, false);
            let pc = rng.next() & !1;
            out.push(Case {
                variant: v,
                enc: None,
                pc,
                sys,
                r,
                seed: u64::from(rng.next()),
                words: [(word >> 16) as u16, word as u16],
                event: 0,
                arg: 0,
            });
        }
        for k in 0..30 * n {
            let (mut sys, r) = state(&mut rng, v, false);
            let pc = rng.next() & !1;
            let event = 1 + k % 3;
            let mut arg = 0;
            match event {
                1 => {
                    arg = rng.below(16);
                    sys[0] &= !0xF000;
                    sys[0] = (sys[0] & !0xF_0000) | (rng.below(arg + 1) << 16);
                }
                2 => sys[0] &= !0x8000,
                _ => sys[0] |= 0x2000,
            }
            out.push(Case {
                variant: v,
                enc: None,
                pc,
                sys,
                r,
                seed: u64::from(rng.next()),
                words: [0, 0],
                event,
                arg,
            });
        }
    }
    out
}

fn line(c: &Case) -> String {
    let mut s = format!("{} {:x}", u32::from(c.variant == Variant::Nvc), c.pc);
    for x in c.sys {
        s.push_str(&format!(" {x:x}"));
    }
    for x in &c.r[1..] {
        s.push_str(&format!(" {x:x}"));
    }
    s.push_str(&format!(
        " {:x} {:x} {:x} {:x} {:x}\n",
        c.seed, c.words[0], c.words[1], c.event, c.arg
    ));
    s
}

fn parse(l: &str) -> Out {
    let f: Vec<u32> = l
        .split_whitespace()
        .map(|t| u32::from_str_radix(t, 16).expect("hex"))
        .collect();
    let mut sys = [0; 10];
    sys.copy_from_slice(&f[1..11]);
    let mut r = [0; 32];
    r[1..].copy_from_slice(&f[11..42]);
    let n = f[45] as usize;
    let writes = (0..n)
        .map(|i| (f[46 + 3 * i], f[47 + 3 * i], f[48 + 3 * i]))
        .collect();
    Out {
        pc: f[0],
        sys,
        r,
        cycles: f[42],
        halt: f[43] != 0,
        halted: f[44] != 0,
        writes,
    }
}

const SYS: [relift_ir::Reg; 9] = [
    regs::EIPC,
    regs::EIPSW,
    regs::FEPC,
    regs::FEPSW,
    regs::ECR,
    regs::PIR,
    regs::TKCW,
    regs::CHCW,
    regs::ADTRE,
];

fn get_psw(st: &State) -> u32 {
    let g = |r: relift_ir::Reg| st.regs[r.index()] as u32;
    (g(regs::IL) << 16)
        | (g(regs::NP) << 15)
        | (g(regs::EP) << 14)
        | (g(regs::AE) << 13)
        | (g(regs::ID) << 12)
        | (g(regs::FPF) << 4)
        | (g(regs::CY) << 3)
        | (g(regs::OV) << 2)
        | (g(regs::S) << 1)
        | g(regs::Z)
}

fn set_psw(st: &mut State, p: u32) {
    let mut s = |r: relift_ir::Reg, v: u32| st.regs[r.index()] = u128::from(v);
    s(regs::Z, p & 1);
    s(regs::S, (p >> 1) & 1);
    s(regs::OV, (p >> 2) & 1);
    s(regs::CY, (p >> 3) & 1);
    s(regs::FPF, (p >> 4) & 0x3F);
    s(regs::ID, (p >> 12) & 1);
    s(regs::AE, (p >> 13) & 1);
    s(regs::EP, (p >> 14) & 1);
    s(regs::NP, (p >> 15) & 1);
    s(regs::IL, (p >> 16) & 0xF);
}

/// Breaks `b` for the mutation check: every constant wider than one bit
/// gets its low bit flipped, every tick (guarded or not) one cycle more,
/// and a constant exit address moves by 4.
fn mutate(b: &mut Block) {
    for i in &mut b.insts {
        match &mut i.op {
            Op::Const(k) if i.width.is_some_and(|w| w.bits() > 1) => {
                *k = Konst::new(k.get() ^ 1);
            }
            Op::Tick(n) | Op::TickIf(_, n) => *n += 1,
            _ => {}
        }
    }
    if let Next::Const(n) = &mut b.exit.next {
        *n ^= 4;
    }
}

fn relift(c: &Case, mutate_blocks: bool) -> Out {
    let mem = RefCell::new(Mem {
        seed: c.seed,
        ..Mem::default()
    });
    mem.borrow_mut().put(c.pc, 2, u32::from(c.words[0]));
    mem.borrow_mut()
        .put(c.pc.wrapping_add(2), 2, u32::from(c.words[1]));
    let mut dev = Dev::default();
    let flags = Flags::default();
    let mut st = State::new(regs::DECLS.len());
    set_psw(&mut st, c.sys[0]);
    for (i, r) in SYS.iter().enumerate() {
        st.regs[r.index()] = u128::from(c.sys[1 + i]);
    }
    for i in 1..32 {
        st.regs[i] = u128::from(c.r[i]);
    }
    if c.event == 3 {
        st.regs[regs::ADTRE.index()] = u128::from(c.pc);
    }
    let opts = Options::new(IoMap::memory(), c.variant);
    let mut run = |pc: u64, st: &mut State| -> u64 {
        let bytes: Vec<u8> = (0..4)
            .map(|i| mem.borrow().get((pc as u32).wrapping_add(i)))
            .collect();
        let mut l = lift_bytes(&bytes, pc, &opts).expect("lifts");
        l.block.verify().expect("verifies");
        if mutate_blocks {
            mutate(&mut l.block);
        }
        interp::run_verified(
            &l.block,
            st,
            &mut Shared(&mem),
            &mut Calls(&flags),
            &mut dev,
        )
        .map(|o| o.next)
        .unwrap_or(pc)
    };
    let mut pc = u64::from(c.pc);
    match c.event {
        0 => pc = run(pc, &mut st),
        1 | 2 => {
            st.regs[regs::RET.index()] = u128::from(c.pc);
            let k = if c.event == 1 {
                Entry::Interrupt
            } else {
                Entry::Nmi
            };
            mem.borrow_mut().put(
                if c.event == 1 {
                    0xFFFF_FE00 | (c.arg << 4)
                } else {
                    0xFFFF_FFD0
                },
                2,
                0,
            );
            pc = run(entry(k, c.arg as u16), &mut st);
            pc = run(pc, &mut st);
        }
        _ => {
            st.regs[regs::RET.index()] = u128::from(c.pc);
            pc = run(entry(Entry::AddressTrap, 0), &mut st);
        }
    }
    let fatal = st.regs[regs::FATAL.index()] as u32;
    if fatal != 0 {
        run(entry(Entry::Fatal, fatal as u16), &mut st);
    }
    let mut sys = [0u32; 10];
    sys[0] = get_psw(&st);
    for (i, r) in SYS.iter().enumerate() {
        sys[1 + i] = st.regs[r.index()] as u32;
    }
    let mut r = [0u32; 32];
    for (i, x) in r.iter_mut().enumerate().skip(1) {
        *x = st.regs[i] as u32;
    }
    Out {
        pc: pc as u32,
        sys,
        r,
        cycles: (dev.clock + flags.fetch.get()) as u32,
        halt: flags.halt.get(),
        halted: flags.halted.get(),
        writes: mem.borrow().writes.clone(),
    }
}

/// The departures from MAME, each with its reason; see
/// `check/oracle/mame/README.md`.
fn departure(c: &Case, mame: &Out, ours: &Out) -> Option<&'static str> {
    let name = c
        .enc
        .and_then(|e| encodings(c.variant).find(|x| x.0 == e).map(|x| x.1));
    if name == Some("BITOP") && c.r[28] == 0 && mame.writes.is_empty() {
        let mut o = ours.clone();
        o.writes.clear();
        if o == *mame {
            return Some("zero-length arithmetic bit string writes its word back");
        }
    }
    None
}

#[test]
fn lifted_v810_matches_mame() {
    let n: u32 = std::env::var("RELIFT_V810_N")
        .ok()
        .and_then(|s| s.parse().ok())
        .unwrap_or(200);
    let seed: u64 = std::env::var("RELIFT_V810_SEED")
        .ok()
        .and_then(|s| s.parse().ok())
        .unwrap_or(31);
    let mutate_blocks = std::env::var_os("RELIFT_V810_MUTATE").is_some();
    let cases = cases(n, seed);
    if let Ok(path) = std::env::var("RELIFT_V810_CASES") {
        let mut input = String::new();
        for c in &cases {
            input.push_str(&line(c));
        }
        relift_cache::write_if_changed(std::path::Path::new(&path), input.as_bytes())
            .unwrap_or_else(|e| panic!("{path}: {e}"));
        eprintln!("{} cases written to {path}", cases.len());
        return;
    }
    let Ok(path) = std::env::var("RELIFT_V810_MAME_OUT") else {
        eprintln!("neither RELIFT_V810_CASES nor RELIFT_V810_MAME_OUT is set; not run");
        return;
    };
    let text = std::fs::read_to_string(&path).unwrap_or_else(|e| panic!("{path}: {e}"));
    let outs: Vec<Out> = text.lines().map(parse).collect();
    assert_eq!(outs.len(), cases.len(), "v810-step answered every case");
    let (mut equal, mut halted) = (0usize, 0usize);
    let mut forms: HashMap<String, bool> = HashMap::new();
    let mut known: HashMap<&str, usize> = HashMap::new();
    let mut bad: HashMap<String, (usize, String)> = HashMap::new();
    let mut clocks: BTreeMap<(String, u32, u32), usize> = BTreeMap::new();
    for (c, m) in cases.iter().zip(&outs) {
        let mut ours = relift(c, mutate_blocks);
        let mut m = m.clone();
        if m.halted {
            halted += 1;
            ours.pc = m.pc;
            ours.cycles = m.cycles;
        }
        let form = match c.enc {
            Some(e) => format!("{:?} {e:?}", c.variant),
            None if c.event == 0 => format!("{:?} illegal", c.variant),
            None => format!("{:?} event {}", c.variant, c.event),
        };
        let expected = if mutate_blocks {
            relift(c, false).cycles
        } else {
            *clocks
                .entry((form.clone(), m.cycles, ours.cycles))
                .or_default() += 1;
            ours.cycles
        };
        if !m.halted {
            m.cycles = expected;
        }
        let caught = forms.entry(form).or_insert(false);
        if ours == m {
            equal += 1;
            continue;
        }
        *caught = true;
        if let Some(d) = departure(c, &m, &ours) {
            *known.entry(d).or_default() += 1;
            continue;
        }
        let key = match c.enc {
            Some(e) => format!("{:?} {e:?}", c.variant),
            None if c.event == 0 => format!("{:?} illegal", c.variant),
            None => format!("{:?} event {}", c.variant, c.event),
        };
        let e = bad.entry(key).or_insert((0, String::new()));
        e.0 += 1;
        if e.1.is_empty() {
            m.writes.truncate(8);
            ours.writes.truncate(8);
            e.1 = format!("{}mame {m:x?}\nours {ours:x?}", line(c));
        }
    }
    let wrong: usize = bad.values().map(|v| v.0).sum();
    eprintln!(
        "{} cases: {equal} equal ({halted} halted), {} known departures {known:?}, {wrong} others",
        cases.len(),
        known.values().sum::<usize>()
    );
    let mut keys: Vec<_> = bad.keys().cloned().collect();
    keys.sort();
    for k in keys.iter().take(40) {
        let (n, ex) = &bad[k];
        eprintln!("{k}: {n}\n{ex}");
    }
    if !mutate_blocks {
        eprintln!("cycles, departures from MAME (form, MAME, relift, cases):");
        for ((form, theirs, ours), n) in &clocks {
            if theirs != ours {
                eprintln!("  {form}\t{theirs}\t{ours}\t{n}");
            }
        }
    }
    if mutate_blocks {
        let caught = forms.values().filter(|c| **c).count();
        eprintln!(
            "mutation caught in {} of {} cases, {caught} of {} forms",
            cases.len() - equal,
            cases.len(),
            forms.len()
        );
        let missed: Vec<_> = forms.iter().filter(|(_, c)| !**c).map(|(f, _)| f).collect();
        eprintln!("forms that missed it: {missed:?}");
        assert!(
            caught * 100 >= forms.len() * 95,
            "the mutation must be caught in 95% of forms"
        );
    } else {
        assert_eq!(wrong, 0, "differences outside the departures");
    }
}
