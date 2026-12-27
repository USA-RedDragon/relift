//! The discovery of a Mega-CD BIOS: the main 68000 walk in rounds from the
//! boot ROM's vectors, the concrete runs that recover the sub BIOS image
//! in PRG-RAM, and the sub 68000 walk over that image from its vectors and
//! the `$5F00` jump table.

use std::collections::BTreeSet;
use std::rc::Rc;

use sha2::{Digest, Sha256};

use crate::arch::{Arch, JUMP_TABLE, M68k};
use crate::boot::{self, Moment};
use crate::engine::{Engine, Limits};
use crate::report::{Code, Open, Report, Slot, SubImage};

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
            steps: 20_000_000,
            rounds: 4,
        }
    }
}

/// The name of a 68000 vector of the main CPU (`sub` false) or the sub
/// CPU.
#[must_use]
pub fn vector_name(v: u32, sub: bool) -> String {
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
        26 if !sub => "external".into(),
        28 if !sub => "hblank".into(),
        30 if !sub => "vblank".into(),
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
    for pc in e.invalid.keys() {
        let site = arch.insn_addr(*pc).unwrap_or(*pc as u32);
        c.unresolved.entry(site).or_default().insert(Open::Invalid);
    }
    for (t, _) in &e.ram_targets {
        if arch.lift(u64::from(*t)).is_none() {
            c.unresolved.entry(*t).or_default().insert(Open::Ram(*t));
        }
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

/// Walks `arch` from `roots` (address and kind) in rounds of table
/// bounding; `watch` is the main CPU's PRG-RAM window, when it is watched.
fn walk<'a>(
    arch: &'a M68k,
    roots: &[(u32, String)],
    watch: Option<(u32, u32, u32)>,
    config: Config,
) -> (Engine<'a>, u32) {
    let mut refs: Vec<u32> = Vec::new();
    let mut risks = Default::default();
    let mut rounds = 0;
    loop {
        rounds += 1;
        let mut eng = Engine::new(
            arch,
            refs.clone(),
            Limits {
                steps: config.steps,
            },
        );
        if let Some((io, lo, hi)) = watch {
            eng.watch_writes(io, lo, hi);
        }
        for (t, k) in roots {
            eng.root(*t, k);
        }
        let mut resumes = BTreeSet::new();
        loop {
            eng.run_round(&mut risks);
            let pending: Vec<_> = eng
                .found
                .keys()
                .copied()
                .filter(|&pc| {
                    arch.byte(pc) == Some(0x4e)
                        && matches!(arch.byte(pc + 1), Some(0x40..=0x4f))
                        && resumes.insert(pc + 2)
                })
                .collect();
            if pending.is_empty() || eng.truncated {
                break;
            }
            for pc in pending {
                eng.root(pc + 2, "trap-return");
            }
        }
        let nr = eng.datarefs();
        if nr == refs || rounds >= config.rounds {
            return (eng, rounds);
        }
        refs = if rounds < 3 {
            let mut s: BTreeSet<u32> = refs.into_iter().collect();
            s.extend(nr);
            s.into_iter().collect()
        } else {
            nr
        };
    }
}

fn vector_roots(arch: &M68k, sub: bool) -> Vec<(u32, String)> {
    (1..48u32)
        .filter_map(|v| {
            let t = arch.long(v * 4)? & 0xFF_FFFF;
            Some((t, format!("vector:{}", vector_name(v, sub))))
        })
        .collect()
}

/// The `JMP` and `JSR` absolute long entries of the jump table.
fn jump_table(arch: &M68k) -> Vec<(u32, Slot)> {
    let mut out = Vec::new();
    let mut a = JUMP_TABLE.0;
    while a + 6 <= JUMP_TABLE.1 {
        let w = arch
            .byte(a)
            .zip(arch.byte(a + 1))
            .map(|(h, l)| u16::from_be_bytes([h, l]));
        let op = match w {
            Some(0x4EF9) => Some("jmp"),
            Some(0x4EB9) => Some("jsr"),
            _ => None,
        };
        if let (Some(op), Some(t)) = (op, arch.long(a + 2)) {
            out.push((
                a,
                Slot {
                    op,
                    target: t & 0xFF_FFFF,
                },
            ));
            a += 6;
        } else {
            a += 2;
        }
    }
    out
}

/// Discovers the code of the Mega-CD boot ROM `bios` (as the user's file,
/// mapped at `$000000` on the main CPU) and of the sub BIOS its boot code
/// writes into PRG-RAM.
#[must_use]
pub fn analyze(bios: &[u8], config: Config) -> Report {
    analyze_with_sp(bios, config, &[])
}

/// Discover a disc system program alongside the uploaded BIOS without treating it as an upload.
#[must_use]
pub fn analyze_with_sp(bios: &[u8], config: Config, sp: &[u8]) -> Report {
    let main = M68k::main(Rc::from(bios));
    let roots = vector_roots(&main, false);
    let (eng, rounds) = walk(&main, &roots, Some((0xA0_0000, 0x2_0000, 0x3_FFFF)), config);
    let starts: BTreeSet<u32> = roots.iter().map(|r| r.0).collect();
    let mut rep = Report {
        main: code_of(&main, &eng, &starts),
        upload_sites: eng.writers.keys().copied().collect(),
        accesses: eng.accesses.clone(),
        rounds,
        ..Report::default()
    };
    let (runs, ups, power_on) = boot::recover(&main, &eng, bios);
    rep.runs = runs;
    let pick = ups
        .iter()
        .find(|u| u.moment == Moment::SubRelease)
        .or_else(|| {
            ups.iter()
                .filter(|u| u.moment == Moment::End)
                .max_by_key(|u| u.mask.iter().filter(|b| **b).count())
        });
    let Some(up) = pick else {
        return rep;
    };
    let mut extended = roots.clone();
    for (pc, _) in &roots {
        if !(0xff_fd00..0xff_fd78).contains(pc) || !(pc - 0xff_fd00).is_multiple_of(6) {
            continue;
        }
        let mut bytes = [None; 6];
        let mut conflict = false;
        for write in rep.accesses.iter().filter(|w| w.write) {
            let addr = write.addr & 0xff_ffff;
            for k in 0..u32::from(write.size) {
                let Some(slot) = bytes.get_mut((addr + k).wrapping_sub(*pc) as usize) else {
                    continue;
                };
                let value = write
                    .value
                    .and_then(|v| v.checked_shr(8 * (u32::from(write.size) - 1 - k)))
                    .map(|v| v as u8);
                conflict |= value.is_none() || (slot.is_some() && *slot != value);
                *slot = value;
            }
        }
        if conflict || bytes.contains(&None) {
            continue;
        }
        let bytes = bytes.map(Option::unwrap);
        if !bytes.starts_with(&[0x4e, 0xf9]) {
            continue;
        }
        let target = u32::from_be_bytes(bytes[2..].try_into().unwrap()) & 0xff_ffff;
        rep.main_stubs.insert(*pc, bytes);
        extended.push((target, format!("ram-vector:{pc:06x}")));
    }
    if !rep.main_stubs.is_empty() {
        let (extra, _) = walk(&main, &extended, None, config);
        rep.main = code_of(&main, &extra, &extended.iter().map(|r| r.0).collect());
    }
    let written = up.mask.iter().filter(|b| **b).count();
    let lo = up.mask.iter().position(|b| *b);
    let hi = up.mask.iter().rposition(|b| *b);
    rep.sub_image = Some(SubImage {
        base: 0,
        bytes: up.bytes.clone(),
        mask: up.mask.clone(),
        written,
        extent: lo.zip(hi).map(|(l, h)| (l as u32, h as u32 + 1)),
        sha256: hex(&Sha256::digest(&up.bytes)),
        moment: up.moment,
        run: up.run,
        power_on_bank: power_on,
    });
    let sub = M68k::sub(Rc::from(up.bytes.as_slice()), Rc::from(up.mask.as_slice()));
    let mut sroots = vector_roots(&sub, true);
    for (a, sl) in jump_table(&sub) {
        rep.jump_table.insert(a, sl);
        sroots.push((a, format!("jump-table:{a:04x}")));
        sroots.push((sl.target, format!("jump-table-target:{a:04x}")));
    }
    let sub = if sp.is_empty() {
        sub
    } else {
        let mut bytes = up.bytes.clone();
        let mut mask = up.mask.clone();
        let range = 0x6000..0x6000 + sp.len();
        if range.end > bytes.len() || mask[range.clone()].contains(&true) {
            return rep;
        }
        bytes[range.clone()].copy_from_slice(sp);
        mask[range].fill(true);
        M68k::sub(Rc::from(bytes), Rc::from(mask))
    };
    let (seng, _) = walk(&sub, &sroots, None, config);
    let sstarts: BTreeSet<u32> = sroots.iter().map(|r| r.0).collect();
    rep.sub = code_of(&sub, &seng, &sstarts);
    rep
}
