//! The discovery of a cartridge: the walk from RESET in emulation mode,
//! then the interrupt handlers in the modes the main code runs in, in
//! rounds (each round bounds tables by the data the previous one saw
//! read).

use std::collections::{BTreeMap, BTreeSet};
use std::rc::Rc;

use relift_cpu_w65c816::{Mode, regs};
use relift_discover::arch::Arch;
use relift_discover::engine::{Engine, Limits, Site};
use relift_snes_formats::{Cart, Map, Options, Vectors};

use crate::arch::{Snes, mode_of, unit};
use crate::report::{Miss, Report};

/// The limits of an analysis.
#[derive(Clone, Copy, Debug)]
pub struct Config {
    /// Abstract block runs per walk.
    pub steps: u64,
    /// Rounds of table bounding.
    pub rounds: u32,
}

impl Default for Config {
    fn default() -> Config {
        Config {
            steps: 2_000_000,
            rounds: 4,
        }
    }
}

/// Discovers the code of the cartridge image `image` (a copier header is
/// skipped).
///
/// # Errors
///
/// The image is not a cartridge `relift-snes-formats` reads.
pub fn analyze(image: &[u8], config: Config) -> relift_snes_formats::Result<Report> {
    let cart = Cart::parse(image, Options::default())?;
    Ok(analyze_rom(
        cart.rom(image),
        cart.map(),
        cart.header.vectors,
        config,
    ))
}

/// The interrupt vectors walked in a mode: native NMI and IRQ in native
/// mode, the emulation ones in emulation mode.
fn handlers(v: &Vectors, mode: Mode) -> [(&'static str, u16); 2] {
    if mode.e {
        [("vector:emu-nmi", v.emu_nmi), ("vector:emu-irq", v.emu_irq)]
    } else {
        [("vector:nmi", v.nmi), ("vector:irq", v.irq)]
    }
}

/// The modes interrupts can come in: every native mode the main code
/// runs in, or emulation mode when it never leaves it.
fn interrupt_modes(found: &BTreeMap<u32, u8>) -> BTreeSet<u8> {
    let modes: BTreeSet<u8> = found
        .keys()
        .filter_map(|b| mode_of(*b))
        .map(Mode::bits)
        .collect();
    let native: BTreeSet<u8> = modes.iter().copied().filter(|m| m & 4 == 0).collect();
    if native.is_empty() { modes } else { native }
}

/// Discovers the code of `rom` on the board map `map` from `vectors`.
#[must_use]
pub fn analyze_rom(rom: &[u8], map: Map, vectors: Vectors, config: Config) -> Report {
    let arch = Snes::new(rom, map, &vectors);
    let mut refs: Vec<u32> = Vec::new();
    let mut risks = Default::default();
    let mut rounds = 0;
    let mut modes;
    let mut ram_roots: BTreeSet<u32> = BTreeSet::new();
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
        let reset = unit(u32::from(vectors.reset), Mode::EMULATION);
        let ctx: Vec<(u16, u32)> = vec![
            (regs::D.0, 0),
            (regs::DB.0, 0),
            (regs::FE.0, 1),
            (regs::FM.0, 1),
            (regs::FX.0, 1),
        ];
        if arch.code(reset) {
            eng.add_frame(reset, "vector:reset", Rc::from(ctx));
        } else {
            ram_roots.insert(reset);
        }
        eng.run_round(&mut risks);
        modes = interrupt_modes(&eng.found);
        for bits in &modes {
            let Some(m) = Mode::from_bits(*bits) else {
                continue;
            };
            for (name, v) in handlers(&vectors, m) {
                if v == 0 {
                    continue;
                }
                let t = unit(u32::from(v), m);
                if arch.code(t) {
                    eng.add_frame(t, name, Rc::from(Vec::new()));
                } else {
                    ram_roots.insert(t);
                }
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
    let mut rep = report(&arch, &eng);
    rep.rounds = rounds;
    rep.handler_modes = modes;
    for t in ram_roots {
        rep.ram_code.insert(t);
        rep.misses.entry(t).or_default().insert(Miss::Ram);
    }
    rep
}

/// The units at the 24-bit address of `t`: `t` itself when it carries a
/// mode, else the ones found there.
fn units(found: &BTreeMap<u32, u8>, by_addr: &BTreeMap<u32, BTreeSet<u32>>, t: u32) -> Vec<u32> {
    if mode_of(t).is_some() {
        return found.contains_key(&t).then_some(t).into_iter().collect();
    }
    by_addr
        .get(&(t & 0xFF_FFFF))
        .map(|s| s.iter().copied().collect())
        .unwrap_or_default()
}

fn report(arch: &Snes, e: &Engine<'_>) -> Report {
    let found = e.found.clone();
    let mut by_addr: BTreeMap<u32, BTreeSet<u32>> = BTreeMap::new();
    let mut banks: BTreeMap<u8, BTreeSet<u32>> = BTreeMap::new();
    for b in found.keys() {
        by_addr.entry(b & 0xFF_FFFF).or_default().insert(*b);
        banks.entry((b >> 16) as u8).or_default().insert(*b);
    }
    let mut rep = Report {
        instructions: found.clone(),
        banks,
        multi_mode: by_addr.values().filter(|s| s.len() > 1).count(),
        steps: e.steps,
        truncated: e.truncated,
        ..Report::default()
    };
    for (t, kind) in &e.funcs {
        for u in units(&found, &by_addr, *t) {
            rep.functions.entry(u).or_insert_with(|| kind.clone());
        }
    }
    for (pc, s) in &e.indirect {
        let Some(site) = arch.insn_addr(*pc) else {
            if s.targets.is_empty() || s.how.contains("value-set") {
                let a = (*pc as u32) & 0xFF_FFFF;
                if !by_addr.contains_key(&a) || s.how.contains("value-set") {
                    rep.misses.entry(a).or_default().insert(Miss::Mode);
                }
            }
            continue;
        };
        if s.how.iter().all(|h| h == "return-moved") {
            continue;
        }
        let after = found.get(&site).map(|len| {
            let a = site & 0xFF_FFFF;
            (a & 0xFF_0000) | (a.wrapping_add(u32::from(*len)) & 0xFFFF)
        });
        let moved = s.how.contains("return-moved");
        let mut proven = BTreeSet::new();
        let mut targets = BTreeSet::new();
        for t in &s.targets {
            if moved && Some(*t & 0xFF_FFFF) == after {
                continue;
            }
            let us = units(&found, &by_addr, *t);
            if us.is_empty() {
                rep.misses.entry(*t).or_default().insert(Miss::Mode);
            }
            if s.proven.contains(t) {
                proven.extend(us.iter().copied());
            }
            targets.extend(us);
        }
        let how: BTreeSet<String> = s
            .how
            .iter()
            .filter(|h| *h != "return-moved")
            .cloned()
            .collect();
        if s.unresolved() && s.kind != "exception" {
            let h: Vec<&str> = how.iter().map(String::as_str).collect();
            rep.misses
                .entry(site)
                .or_default()
                .insert(Miss::Indirect(h.join(",")));
        }
        rep.indirect.insert(
            site,
            Site {
                kind: s.kind,
                how,
                targets,
                proven,
            },
        );
    }
    for pc in e.invalid.keys() {
        let site = arch.insn_addr(*pc).unwrap_or(*pc as u32);
        rep.misses.entry(site).or_default().insert(Miss::Invalid);
    }
    for (t, _) in &e.ram_targets {
        rep.ram_code.insert(*t);
        rep.misses.entry(*t).or_default().insert(Miss::Ram);
    }
    rep.assumed_returns = e
        .assumed
        .iter()
        .filter_map(|p| arch.insn_addr(*p))
        .collect();
    for (pc, s) in &e.stops {
        if let Some(a) = arch.insn_addr(*pc) {
            rep.stops.insert(a, *s);
        }
    }
    rep
}
