//! The discovery of a boot ROM: the SH-4 walk from the reset vector over
//! the ROM, the concrete runs of every frame that writes the first 64 KiB
//! of system RAM (the code the ROM copies there), and the walk again with
//! that RAM as code, rooted at the copied entry points and the system call
//! vectors, until no new code appears.

use std::collections::{BTreeMap, BTreeSet};
use std::rc::Rc;

use relift_cpu_sh::{Variant, regs};
use relift_discover::arch::Arch;
use relift_discover::engine::{Engine, Limits, Risks};
use relift_discover::upload;

use crate::arch::{Image, Sh4, phys, ram_phys};
use crate::hw::{self, SPI_71};
use crate::reply;
use crate::report::{Access, CopyRun, Report};
use crate::run::{Dc, WINDOW, WINDOW_LEN};

/// The address the SH-4 starts at after a power-on reset.
pub const RESET: u32 = 0xA000_0000;

/// The system call vectors games call through: P1 addresses of the
/// longwords at 0x8C0000B0 to 0x8C0000E0.
pub const VECTORS: [u32; 4] = [0x8C00_00B0, 0x8C00_00B4, 0x8C00_00B8, 0x8C00_00BC];

/// The other longwords of the vector block the report reads.
pub const VECTOR_BLOCK: (u32, u32) = (0x8C00_00B0, 0x8C00_00E4);

/// The limits of an analysis.
#[derive(Clone, Copy, Debug)]
pub struct Config {
    /// Abstract block runs per walk.
    pub steps: u64,
    /// Rounds of copied-RAM recovery.
    pub rounds: u32,
}

impl Default for Config {
    fn default() -> Config {
        Config {
            steps: 20_000_000,
            rounds: 4,
        }
    }
}

fn walk<'a>(
    arch: &'a Sh4,
    roots: &BTreeSet<(u32, String)>,
    steps: u64,
    risks: &mut Risks,
) -> Engine<'a> {
    let mut eng = Engine::new(arch, Vec::new(), Limits { steps });
    eng.watch_writes(
        0,
        0x8000_0000 | WINDOW,
        0x8000_0000 | (WINDOW + WINDOW_LEN - 1),
    );
    for (r, k) in roots {
        eng.root(*r, k);
    }
    eng.run_round(risks);
    eng
}

fn merge(images: &mut Vec<Image>, bytes: &[u8], mask: &[bool]) -> bool {
    let mut b: Vec<u8> = images
        .first()
        .map_or_else(|| vec![0; bytes.len()], |i| i.bytes.to_vec());
    let mut m: Vec<bool> = images
        .first()
        .map_or_else(|| vec![false; bytes.len()], |i| i.valid.to_vec());
    let mut changed = false;
    for k in 0..bytes.len() {
        if mask[k] && (!m[k] || b[k] != bytes[k]) {
            b[k] = bytes[k];
            m[k] = true;
            changed = true;
        }
    }
    *images = vec![Image {
        base: WINDOW,
        bytes: Rc::from(b),
        valid: Rc::from(m),
    }];
    changed
}

fn vector_roots(arch: &Sh4) -> Vec<(u32, String)> {
    let mut out = Vec::new();
    let mut a = VECTOR_BLOCK.0;
    while a < VECTOR_BLOCK.1 {
        if let Some(t) = arch.rom(a, 4)
            && ram_phys(a).is_some()
            && arch.code(t)
        {
            out.push((t, format!("vector:{a:08x}")));
        }
        a += 4;
    }
    out
}

/// Discovers the code of the boot ROM `rom` (2 MiB, as the user's file) and
/// of the code it copies to RAM.
#[must_use]
pub fn analyze(rom: &[u8], config: Config) -> Report {
    let rom: Rc<[u8]> = Rc::from(rom);
    let mut images: Vec<Image> = Vec::new();
    let mut roots: BTreeSet<(u32, String)> = BTreeSet::from([(RESET, "reset".to_string())]);
    let mut copies = Vec::new();
    let mut rounds = 0;
    let mut risks = Risks::default();
    loop {
        rounds += 1;
        let arch = Sh4::new(rom.clone(), images.clone());
        let eng = walk(&arch, &roots, config.steps, &mut risks);
        let mut grew = false;
        let (runs, ups) = upload::recover(
            &arch,
            &eng,
            regs::file(Variant::Sh4).len(),
            &|| Dc { rom: &rom },
            None,
        );
        for (i, run) in runs.iter().enumerate() {
            let image = ups.iter().find(|u| u.run == i);
            copies.push(CopyRun {
                round: rounds,
                run: run.clone(),
                written: image.map_or(0, |u| u.mask.iter().filter(|b| **b).count()),
            });
            if let Some(u) = image {
                grew |= merge(&mut images, &u.bytes, &u.mask);
            }
        }
        let arch2 = Sh4::new(rom.clone(), images.clone());
        for (t, _) in &eng.ram_targets {
            if arch2.code(*t) {
                grew |= roots.insert((*t, "ram-target".into()));
            }
        }
        for r in vector_roots(&arch2) {
            grew |= roots.insert(r);
        }
        if !grew || rounds >= config.rounds {
            return finish(rom, images, &roots, copies, rounds, config, &mut risks);
        }
    }
}

fn finish(
    rom: Rc<[u8]>,
    images: Vec<Image>,
    roots: &BTreeSet<(u32, String)>,
    copies: Vec<CopyRun>,
    rounds: u32,
    config: Config,
    risks: &mut Risks,
) -> Report {
    let arch = Sh4::new(rom, images.clone());
    let eng = walk(&arch, roots, config.steps, risks);
    let mut rep = Report {
        rounds,
        copies,
        truncated: eng.truncated,
        steps: eng.steps,
        ..Report::default()
    };
    rep.instructions = eng.found.clone();
    rep.functions = eng.funcs.clone();
    rep.roots = roots.iter().cloned().collect();
    if let Some(i) = images.first() {
        let lo = i.valid.iter().position(|b| *b);
        let hi = i.valid.iter().rposition(|b| *b);
        rep.copied = lo
            .zip(hi)
            .map(|(l, h)| (i.base + l as u32, i.base + h as u32 + 1));
        rep.copied_bytes = i.valid.iter().filter(|b| **b).count();
    }
    let mut indirect: BTreeMap<u32, BTreeSet<u32>> = BTreeMap::new();
    for (pc, s) in &eng.indirect {
        let Some(a) = arch.insn_addr(*pc) else {
            continue;
        };
        if !s.targets.is_empty() {
            indirect.insert(a, s.targets.clone());
        }
        if s.unresolved() {
            if !s.targets.is_empty() {
                rep.candidates.insert(a, s.targets.clone());
            }
            if s.kind != "exception" {
                let how: Vec<&str> = s.how.iter().map(String::as_str).collect();
                rep.unresolved
                    .insert(a, format!("indirect: {}", how.join(",")));
            }
        } else {
            let proven = if s.how.contains("bounded") {
                &s.proven
            } else {
                &s.targets
            };
            rep.resolved.insert(a, proven.clone());
            if s.targets != *proven {
                rep.candidates
                    .insert(a, s.targets.difference(proven).copied().collect());
            }
        }
    }
    for pc in eng.invalid.keys() {
        rep.unresolved.insert(*pc as u32, "invalid".into());
    }
    for (t, k) in &eng.ram_targets {
        if !arch.code(*t) {
            rep.unresolved
                .insert(*t, format!("{k} into ram without code"));
        }
    }
    for (pc, s) in &eng.stops {
        rep.stops.insert(*pc as u32, s.name().to_string());
    }
    for a in &eng.accesses {
        let Some(p) = phys(a.addr) else {
            rep.onchip.insert(Access {
                region: "sh4-p4",
                addr: a.addr,
                size: a.size,
                write: a.write,
                name: None,
                pcs: BTreeSet::new(),
                values: BTreeSet::new(),
            });
            continue;
        };
        let Some(region) = hw::region(p) else {
            continue;
        };
        let name = if region == "g1-gdrom" {
            hw::gdrom_register(p, a.write)
        } else {
            None
        };
        let key = (p, a.size, a.write);
        let e = rep.devices.entry(key).or_insert_with(|| Access {
            region,
            addr: p,
            size: a.size,
            write: a.write,
            name,
            pcs: BTreeSet::new(),
            values: BTreeSet::new(),
        });
        e.pcs.insert(a.pc);
        if let Some(v) = a.value {
            e.values.insert(v);
        }
    }
    let starts: BTreeSet<u32> = roots.iter().map(|r| r.0).collect();
    rep.reply_71 = reply::trace(&arch, &starts, &indirect, SPI_71 as u8);
    rep
}
