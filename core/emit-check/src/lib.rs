//! The differential check every emitter runs: random blocks over every IR
//! operation, run through a printer's output and through
//! `relift_ir::interp`, the definition of every operation, must leave the
//! same registers, memory, exclusive monitor and exit; and the same blocks
//! with one operation broken ([`mutate`]) must be caught.
//!
//! A printer implements [`Printer`]: it turns a batch of blocks into code
//! of its own (one function per block, entered at the block and leaving
//! after its one exit), runs it on the given states and reports what each
//! run left ([`Snap`]). Its [`Profile`] names what it cannot express yet,
//! so the generator leaves those operations out and the gap stays visible
//! in one place. [`check`] does the rest.
//!
//! The sample is sized for CI; `RELIFT_EMIT_CHECK=full` runs the full sizes
//! ([`scale`]) and `RELIFT_EMIT_SEED` picks another seed ([`seed`]).

pub mod mutate;
pub mod ops;

use std::collections::BTreeSet;

use relift_ir::Block;

pub use ops::{Input, Mix, Profile, Snap};

/// The guest memory window a block may touch, from guest address 0.
pub const WINDOW: usize = 0x1_0000;

/// A memory image whose `Debug` names its length and a hash, so a failure
/// message stays short.
#[derive(Clone, PartialEq, Eq)]
pub struct Bytes(pub Vec<u8>);

impl std::fmt::Debug for Bytes {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "{} bytes, hash {:016x}", self.0.len(), fnv(&self.0))
    }
}

/// The FNV-1a hash of `bytes`.
pub fn fnv(bytes: &[u8]) -> u64 {
    bytes.iter().fold(0xcbf2_9ce4_8422_2325u64, |h, b| {
        (h ^ u64::from(*b)).wrapping_mul(0x0100_0000_01b3)
    })
}

/// The first offsets where `a` and `b` differ, for failure messages.
pub fn diff_bytes(a: &Bytes, b: &Bytes) -> String {
    let d: Vec<String> =
        a.0.iter()
            .zip(&b.0)
            .enumerate()
            .filter(|(_, (x, y))| x != y)
            .take(8)
            .map(|(i, (x, y))| format!("{i:#x}: {x:02x} vs {y:02x}"))
            .collect();
    d.join(", ")
}

/// The [`WINDOW`] bytes of guest memory seed `seed` stands for: an
/// xorshift stream, the same one a printer's harness in another language
/// can compute from the seed alone.
pub fn fill(seed: u64) -> Vec<u8> {
    let mut x = seed | 1;
    (0..WINDOW)
        .map(|_| {
            x ^= x << 13;
            x ^= x >> 7;
            x ^= x << 17;
            (x.wrapping_mul(0x2545_f491_4f6c_dd1d) >> 56) as u8
        })
        .collect()
}

/// How many cases a check runs: a small sample by default, the full run
/// when `RELIFT_EMIT_CHECK=full`.
pub fn scale(ci: u64, full: u64) -> u64 {
    match std::env::var("RELIFT_EMIT_CHECK") {
        Ok(v) if v == "full" => full,
        _ => ci,
    }
}

/// The seed: `RELIFT_EMIT_SEED`, else 1.
pub fn seed() -> u64 {
    std::env::var("RELIFT_EMIT_SEED")
        .ok()
        .and_then(|s| s.parse().ok())
        .unwrap_or(1)
}

/// A small deterministic generator.
pub struct Rng(u64);

impl Rng {
    /// The generator of check `label` under `seed`.
    pub fn new(label: &str, seed: u64) -> Rng {
        let mut h = 0xcbf2_9ce4_8422_2325u64 ^ seed.wrapping_mul(0x9e37_79b9_7f4a_7c15);
        for b in label.bytes() {
            h = (h ^ u64::from(b)).wrapping_mul(0x0100_0000_01b3);
        }
        Rng(h | 1)
    }
    pub fn word(&mut self) -> u64 {
        let mut x = self.0;
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        self.0 = x;
        x.wrapping_mul(0x2545_f491_4f6c_dd1d)
    }
    pub fn below(&mut self, n: u64) -> u64 {
        self.word() % n.max(1)
    }
    pub fn chance(&mut self, p: f64) -> bool {
        (self.word() >> 11) as f64 / (1u64 << 53) as f64 <= p
    }
    pub fn pick<T: Copy>(&mut self, xs: &[T]) -> T {
        xs[self.below(xs.len() as u64) as usize]
    }
    pub fn wide(&mut self) -> u128 {
        (u128::from(self.word()) << 64) | u128::from(self.word())
    }
    /// A value of width `w` biased to edge cases.
    pub fn value(&mut self, w: relift_ir::Width) -> u128 {
        let m = w.mask();
        let v = match self.below(8) {
            0 => 0,
            1 => m,
            2 => 1u128 << (w.bits() - 1),
            3 => (1u128 << (w.bits() - 1)).wrapping_sub(1),
            4 => self.below(17).into(),
            _ => self.wide(),
        };
        v & m
    }
}

/// An emitter as the check drives it.
pub trait Printer {
    /// What it can express.
    fn profile(&self) -> Profile;

    /// Builds `blocks` as one function each and runs function `k` on the
    /// state of each `(k, input)`, in order, giving what each run left.
    /// A block leaves after its one exit (or its guard's slow path) with
    /// the exit target as the run's `pc`.
    fn run(&mut self, blocks: &[Block], runs: &[(usize, &Input)]) -> Vec<Snap>;
}

/// The sizes of one check.
#[derive(Clone, Copy, Debug)]
pub struct Sizes {
    /// Blocks in all.
    pub blocks: u64,
    /// States per block.
    pub states: u64,
    /// Blocks per call of [`Printer::run`].
    pub batch: usize,
}

/// What one check saw.
#[derive(Debug, Default)]
pub struct Report {
    /// Runs in all.
    pub total: u64,
    /// Runs that left what the interpreter left.
    pub matched: u64,
    /// Runs that left for a guard's slow path.
    pub slow: u64,
    /// Runs where the broken block means something else.
    pub seen: u64,
    /// Of those, the runs where the printer's broken code differed too.
    pub caught: u64,
    /// The first difference, with the block.
    pub first: Option<String>,
    /// The atomic, cipher and binary16 shapes the blocks used
    /// ([`ops::shapes`]).
    pub reached: BTreeSet<String>,
}

impl Report {
    /// Panics when a run differed or the mutation control missed a break.
    pub fn assert(&self, what: &str) {
        println!(
            "{what}: {} states, {} matched, {} slow path; mutation caught {}/{}",
            self.total, self.matched, self.slow, self.caught, self.seen
        );
        if let Some(f) = &self.first {
            panic!("{what}: first difference:\n{f}");
        }
        assert!(
            self.seen > 0 && self.caught == self.seen,
            "{what}: mutation control: caught {}/{}",
            self.caught,
            self.seen
        );
    }
}

/// Runs the check `label` of `mix` blocks through `p`: every run must
/// match the interpreter, and every run where a broken block
/// ([`mutate::mutate`], or [`mutate::mutate_newer`] for [`Mix::Newer`])
/// means something else must differ in the printer's code too.
pub fn check(p: &mut dyn Printer, label: &str, mix: Mix, sizes: Sizes) -> Report {
    check_seeded(p, label, mix, sizes, seed())
}

/// Runs the same atomic, cipher and binary16 corpus in either backend.
pub fn common_parity(p: &mut dyn Printer) -> Report {
    assert_eq!(p.profile(), Profile::COMMON);
    let sizes = Sizes {
        blocks: 240,
        states: 4,
        batch: 40,
    };
    let rep = check_seeded(p, "common-parity", Mix::Newer, sizes, 73);
    for shape in ["cas 64", "Add 128", "AesSubBytes", "Add 16->16"] {
        assert!(rep.reached.contains(shape), "control: did not run {shape}");
    }
    rep
}

/// Runs the check with a specific seed, independent of the environment.
pub fn check_seeded(p: &mut dyn Printer, label: &str, mix: Mix, sizes: Sizes, seed: u64) -> Report {
    assert!(sizes.batch > 0, "a batch must make progress");
    let profile = p.profile();
    let mut r = Rng::new(label, seed);
    let mut rep = Report::default();
    let mut done = 0;
    while done < sizes.blocks {
        let k = (sizes.batch as u64).min(sizes.blocks - done) as usize;
        let blocks: Vec<Block> = (0..k)
            .map(|i| ops::block(&mut r, ops::PC + 16 * i as u64, mix, profile))
            .collect();
        for b in &blocks {
            ops::shapes(b, &mut rep.reached);
        }
        let mut broken = blocks.clone();
        for b in &mut broken {
            match mix {
                Mix::All => mutate::mutate(b),
                Mix::Newer => mutate::mutate_newer(b),
            };
        }
        let inputs: Vec<(usize, Input)> = (0..k)
            .flat_map(|i| (0..sizes.states).map(move |_| i))
            .map(|i| (i, ops::input(&mut r)))
            .collect();
        let want: Vec<Snap> = inputs
            .iter()
            .map(|(i, inp)| ops::interpret(&blocks[*i], inp).expect("the block runs"))
            .collect();
        let runs: Vec<(usize, &Input)> = inputs.iter().map(|(i, inp)| (*i, inp)).collect();
        let got = p.run(&blocks, &runs);
        assert_eq!(got.len(), runs.len(), "one result per run");
        let differ: Vec<usize> = (0..runs.len())
            .filter(|&n| {
                let (i, inp) = runs[n];
                ops::interpret(&broken[i], inp).is_some_and(|x| x != want[n])
            })
            .collect();
        let bad_runs: Vec<(usize, &Input)> = differ.iter().map(|&n| runs[n]).collect();
        let got_bad = if bad_runs.is_empty() {
            Vec::new()
        } else {
            p.run(&broken, &bad_runs)
        };
        assert_eq!(got_bad.len(), bad_runs.len(), "one result per mutation");
        for (n, ((i, _), g)) in runs.iter().zip(&got).enumerate() {
            rep.total += 1;
            rep.slow += u64::from(want[n].slow);
            if *g == want[n] {
                rep.matched += 1;
            } else if rep.first.is_none() {
                rep.first = Some(format!(
                    "{label}: seed={seed}, block={}, state={}\n{}\nwant {:x?}\ngot {g:x?}\nmemory {}",
                    done + *i as u64,
                    n as u64 % sizes.states,
                    blocks[*i],
                    want[n],
                    diff_bytes(&want[n].mem, &g.mem)
                ));
            }
        }
        rep.seen += differ.len() as u64;
        for (&n, g) in differ.iter().zip(&got_bad) {
            rep.caught += u64::from(*g != want[n]);
        }
        done += k as u64;
    }
    rep
}

#[test]
fn memory_bytes_match_the_high_bytes_of_the_seeded_stream() {
    let mut stream = Rng::new("memory", 0);
    let bytes = fill(fnv(b"memory"));
    assert_eq!(bytes.len(), WINDOW);
    for byte in bytes {
        assert_eq!(byte, (stream.word() >> 56) as u8);
    }
}
