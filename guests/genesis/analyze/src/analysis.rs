//! The discovery of a cartridge: the 68000 walk in rounds (each round
//! bounds tables by the data the previous one saw read), the Z80 uploads
//! and a Z80 walk over each image.

use std::collections::{BTreeMap, BTreeSet, HashSet};
use std::rc::Rc;

use sha2::{Digest, Sha256};

use crate::arch::{Arch, M68k, Z80};
use crate::engine::{Engine, Limits};
use crate::report::{Code, Image, Open, Report};
use crate::upload;

/// The limits of an analysis.
#[derive(Clone, Copy, Debug)]
pub struct Config {
    /// Abstract block runs per walk.
    pub steps: u64,
    /// Rounds of table bounding.
    pub rounds: u32,
    /// Recover and walk the Z80 images.
    pub z80: bool,
}

impl Default for Config {
    fn default() -> Config {
        Config {
            steps: 20_000_000,
            rounds: 4,
            z80: true,
        }
    }
}

/// The name of a 68000 vector.
#[must_use]
pub fn vector_name(v: u32) -> String {
    match v {
        1 => "reset".into(),
        2 => "bus-error".into(),
        3 => "address-error".into(),
        4 => "illegal".into(),
        5 => "zero-divide".into(),
        6 => "chk".into(),
        7 => "trapv".into(),
        8 => "privilege".into(),
        9 => "trace".into(),
        10 => "line-a".into(),
        11 => "line-f".into(),
        24 => "spurious".into(),
        26 => "external".into(),
        28 => "hblank".into(),
        30 => "vblank".into(),
        25..=31 => format!("level{}", v - 24),
        32..=47 => format!("trap{}", v - 32),
        _ => format!("vector{v}"),
    }
}

fn code_of(arch: &dyn Arch, e: &Engine<'_>, roots: &BTreeSet<u32>) -> Code {
    let mut c = Code {
        instructions: e.found.clone(),
        functions: e.funcs.clone(),
        steps: e.steps,
        truncated: e.truncated,
        ..Code::default()
    };
    for (pc, s) in &e.indirect {
        if let Some(a) = arch.insn_addr(*pc) {
            c.indirect.insert(a, s.clone());
            if s.unresolved() && s.kind != "exception" {
                let how: Vec<&str> = s.how.iter().map(String::as_str).collect();
                c.unresolved
                    .entry(a)
                    .or_default()
                    .insert(Open::Indirect(how.join(",")));
            }
        }
    }
    for (pc, fid) in &e.invalid {
        let site = arch.insn_addr(*pc).unwrap_or(*pc as u32);
        let _ = fid;
        c.unresolved.entry(site).or_default().insert(Open::Invalid);
    }
    for (t, _) in &e.ram_targets {
        c.unresolved.entry(*t).or_default().insert(Open::Ram(*t));
    }
    c.assumed_returns = e
        .assumed
        .iter()
        .filter_map(|p| arch.insn_addr(*p))
        .collect();
    for (pc, s) in &e.stops {
        if let Some(a) = arch.insn_addr(*pc) {
            c.stops.insert(a, *s);
        }
    }
    let mut leaders: BTreeSet<u32> = roots.clone();
    leaders.extend(c.functions.keys().copied());
    for s in c.indirect.values() {
        leaders.extend(s.targets.iter().copied());
    }
    for (pc, len) in &c.instructions {
        if let Some(i) = arch.lift(u64::from(*pc)) {
            let end = pc + u32::from(*len);
            match i.block.exit.next {
                relift_ir::Next::Const(n) if n == u64::from(end) => {}
                relift_ir::Next::Const(n) => {
                    leaders.insert(n as u32);
                    leaders.insert(end);
                }
                relift_ir::Next::Select {
                    taken, not_taken, ..
                } => {
                    for t in [taken, not_taken] {
                        if let Some(a) = arch.insn_addr(t) {
                            leaders.insert(a);
                        }
                    }
                    leaders.insert(end);
                }
                relift_ir::Next::Dynamic(_) => {
                    leaders.insert(end);
                }
            }
            if !matches!(i.block.exit.flow, relift_ir::Flow::Jump) {
                leaders.insert(end);
            }
        }
    }
    let mut cur: Option<(u32, u32)> = None;
    for (pc, len) in &c.instructions {
        let end = pc + u32::from(*len);
        cur = match cur {
            Some((s, e)) if e == *pc && !leaders.contains(pc) => Some((s, end)),
            Some(b) => {
                c.blocks.push(b);
                Some((*pc, end))
            }
            None => Some((*pc, end)),
        };
    }
    if let Some(b) = cur {
        c.blocks.push(b);
    }
    c
}

fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

/// Discovers the code of the 68000 ROM `rom` (deinterleaved) and of the
/// Z80 driver images it uploads.
#[must_use]
pub fn analyze(rom: &[u8], config: Config) -> Report {
    let arch = M68k::new(Rc::from(rom));
    let mut refs: Vec<u32> = Vec::new();
    let mut risks = Default::default();
    let mut rounds = 0;
    let mut roots = BTreeSet::new();
    let mut eng;
    loop {
        rounds += 1;
        eng = Engine::new(
            &arch,
            refs.clone(),
            Limits {
                steps: config.steps,
            },
        );
        eng.watch_writes(0x80_0000, 0xA0_0000, 0xA0_3FFF);
        for v in 1..48u32 {
            let Some(t) = arch.rom(v * 4, 4) else {
                continue;
            };
            let t = t & 0xFF_FFFF;
            if eng.is_code_ptr(t) {
                roots.insert(t);
                eng.root(t, &format!("vector:{}", vector_name(v)));
            }
        }
        eng.run_round(&mut risks);
        let nr = eng.datarefs();
        if nr == refs || rounds >= config.rounds {
            break;
        }
        refs = if rounds < 3 {
            let mut s: BTreeSet<u32> = refs.into_iter().collect();
            s.extend(nr);
            s.into_iter().collect()
        } else {
            nr
        };
    }
    let mut rep = Report {
        m68k: code_of(&arch, &eng, &roots),
        upload_sites: eng.writers.keys().copied().collect(),
        accesses: eng.accesses.clone(),
        rounds,
        ..Report::default()
    };
    if !config.z80 {
        return rep;
    }
    let mut observed = BTreeSet::new();
    let (runs, ups) = upload::recover(&arch, &eng, &mut observed);
    rep.accesses.retain(|a| !observed.contains(a));
    rep.upload_writes = crate::WriteSpan::collect(&observed);
    drop(observed);
    rep.runs = runs;
    let mailbox: HashSet<u16> = rep
        .accesses
        .iter()
        .filter(|a| a.write && (0xA0_0000..0xA0_4000).contains(&a.addr))
        .flat_map(|a| a.addr..a.addr + u32::from(a.size))
        .chain(rep.upload_writes.iter().flat_map(|s| s.start..s.end))
        .filter(|a| (0xA0_0000..0xA0_4000).contains(a))
        .map(|a| (a & 0x1FFF) as u16)
        .collect();
    for up in ups {
        let written = up.mask.iter().filter(|b| **b).count();
        let lo = up.mask.iter().position(|b| *b);
        let hi = up.mask.iter().rposition(|b| *b);
        let extent = lo.zip(hi).map(|(l, h)| (l as u16, h as u16 + 1));
        let sha256 = hex(&Sha256::digest(&up.bytes));
        let (code, smc) = z80_code(&up.bytes, &up.mask, &mailbox, None, config);
        rep.images.push(Image {
            bytes: up.bytes,
            written,
            extent,
            sha256,
            moment: up.moment,
            run: up.run,
            code,
            self_modified: smc,
        });
    }
    rep
}

/// Walk a captured 8 KiB Z80 RAM image with its mask of known upload bytes.
#[must_use]
pub fn z80_upload_code(bytes: &[u8; 0x2000], mask: &[bool; 0x2000], config: Config) -> Code {
    z80_code(bytes, mask, &HashSet::new(), None, config).0
}

/// Walk a resumed upload from instruction boundaries proved in the preceding image.
/// Registers and the stack contents are unknown at the pause.
#[must_use]
pub fn z80_resume_code(
    bytes: &[u8; 0x2000],
    mask: &[bool; 0x2000],
    previous: &Code,
    config: Config,
) -> Code {
    z80_code(bytes, mask, &HashSet::new(), Some(previous), config).0
}

/// The most patched variants of a Z80 image the walk tries.
const VARIANTS: usize = 64;

/// One walk of a Z80 image: its code and the constant byte stores it saw.
fn z80_walk(
    image: &Rc<[u8]>,
    valid: &Rc<[bool]>,
    vol: &HashSet<u16>,
    roots: &BTreeSet<u32>,
    resumed: bool,
    config: Config,
) -> (Code, BTreeMap<(u16, u8), BTreeSet<u32>>) {
    let arch = Z80::new(image.clone(), valid.clone(), vol.clone());
    let mut e = Engine::new(
        &arch,
        Vec::new(),
        Limits {
            steps: config.steps,
        },
    );
    e.watch_writes(0x4000, 1, 0);
    for &pc in roots {
        e.root(
            pc,
            match pc {
                0x38 => "vector:im1",
                0 if !resumed => "vector:reset",
                _ => "upload:resume",
            },
        );
    }
    e.run();
    let mut stores: BTreeMap<(u16, u8), BTreeSet<u32>> = BTreeMap::new();
    for (k, vs) in &e.stores {
        if let crate::engine::Key::Ram(a, n) = k {
            stores
                .entry(((a & 0x1FFF) as u16, *n))
                .or_default()
                .extend(vs.iter().copied());
        }
    }
    (code_of(&arch, &e, roots), stores)
}

/// The Z80 code of an image: walked once to find the bytes the driver
/// stores to, again with those bytes not constant, and again over each
/// image the driver makes by storing a constant into a byte of its own
/// found code (self-modifying code: patched jump targets, hooks set to
/// `RET`), until no new code appears. The code is the union.
fn z80_code(
    bytes: &[u8],
    mask: &[bool],
    mailbox: &HashSet<u16>,
    previous: Option<&Code>,
    config: Config,
) -> (Code, BTreeSet<u16>) {
    let image: Rc<[u8]> = Rc::from(bytes);
    let valid: Rc<[bool]> = Rc::from(mask);
    if mask.iter().zip(bytes).all(|(m, b)| !*m || *b == 0) {
        return (Code::default(), BTreeSet::new());
    }
    let roots = previous.map_or_else(
        || BTreeSet::from([0, 0x38]),
        |code| code.instructions.keys().copied().chain([0x38]).collect(),
    );
    let resumed = previous.is_some();
    let (_, first) = z80_walk(&image, &valid, mailbox, &roots, resumed, config);
    let mut vol = mailbox.clone();
    vol.extend(
        first
            .keys()
            .flat_map(|(a, n)| (0..u16::from(*n)).map(move |k| (a + k) & 0x1FFF)),
    );
    let (mut code, mut stores) = z80_walk(&image, &valid, &vol, &roots, resumed, config);
    let mut tried: BTreeSet<(u16, u8, u32)> = BTreeSet::new();
    let mut smc = BTreeSet::new();
    let bytes_of = |code: &Code| -> BTreeSet<u16> {
        code.instructions
            .iter()
            .flat_map(|(pc, len)| (0..u32::from(*len)).map(move |k| ((pc + k) & 0x1FFF) as u16))
            .collect()
    };
    let put = |img: &mut [u8], a: u16, n: u8, v: u32| {
        for k in 0..u16::from(n) {
            img[usize::from((a + k) & 0x1FFF)] = (v >> (8 * k)) as u8;
        }
    };
    for _ in 0..VARIANTS {
        let cb = bytes_of(&code);
        let hits = |a: u16, n: u8| (0..u16::from(n)).any(|k| cb.contains(&((a + k) & 0x1FFF)));
        let next = stores
            .iter()
            .filter(|((a, n), _)| hits(*a, *n))
            .flat_map(|((a, n), vs)| vs.iter().map(move |v| (*a, *n, *v)))
            .find(|p| !tried.contains(p));
        let Some((a, n, v)) = next else {
            break;
        };
        tried.insert((a, n, v));
        for k in 0..u16::from(n) {
            smc.insert((a + k) & 0x1FFF);
        }
        let mut patched = bytes.to_vec();
        for ((b, m), vs) in &stores {
            if vs.len() == 1 && hits(*b, *m) && (*b, *m) != (a, n) {
                put(&mut patched, *b, *m, *vs.iter().next().unwrap_or(&0));
            }
        }
        put(&mut patched, a, n, v);
        let pimg: Rc<[u8]> = Rc::from(patched);
        let (c, st) = z80_walk(&pimg, &valid, &vol, &roots, resumed, config);
        for (k, l) in c.instructions {
            code.instructions.entry(k).or_insert(l);
        }
        for (k, f) in c.functions {
            code.functions.entry(k).or_insert(f);
        }
        for (k, s) in c.indirect {
            let e = code.indirect.entry(k).or_insert_with(|| s.clone());
            e.how.extend(s.how);
            e.targets.extend(s.targets);
            e.proven.extend(s.proven);
        }
        for (k, o) in c.unresolved {
            code.unresolved.entry(k).or_default().extend(o);
        }
        code.stops.extend(c.stops);
        code.steps += c.steps;
        code.truncated |= c.truncated;
        for (k, vs) in st {
            stores.entry(k).or_default().extend(vs);
        }
    }
    let cb = bytes_of(&code);
    for (a, n) in stores.keys() {
        for k in 0..u16::from(*n) {
            let x = (a + k) & 0x1FFF;
            if cb.contains(&x) {
                smc.insert(x);
            }
        }
    }
    let resolved: BTreeSet<u32> = code
        .indirect
        .iter()
        .filter(|(_, s)| !s.unresolved())
        .map(|(a, _)| *a)
        .collect();
    code.unresolved.retain(|a, _| !resolved.contains(a));
    code.blocks = blocks_of(&code);
    (code, smc)
}

fn blocks_of(code: &Code) -> Vec<(u32, u32)> {
    let mut out: Vec<(u32, u32)> = Vec::new();
    let leaders: BTreeSet<u32> = code
        .functions
        .keys()
        .copied()
        .chain(
            code.indirect
                .values()
                .flat_map(|s| s.targets.iter().copied()),
        )
        .chain(code.blocks.iter().map(|b| b.0))
        .collect();
    for (pc, len) in &code.instructions {
        let end = pc + u32::from(*len);
        match out.last_mut() {
            Some(b) if b.1 == *pc && !leaders.contains(pc) => b.1 = end,
            _ => out.push((*pc, end)),
        }
    }
    out
}
