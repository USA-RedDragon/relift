//! The discovery of a Mega-CD BIOS: the main 68000 walk in rounds from the
//! boot ROM's vectors, the concrete runs that recover the sub BIOS image
//! in PRG-RAM, and the sub 68000 walk over that image from its vectors and
//! the `$5F00` jump table.

use std::collections::BTreeSet;
use std::rc::Rc;

use sha2::{Digest, Sha256};

use crate::arch::{Arch, IP_BASE, JUMP_TABLE, M68k, SP_BASE};
use crate::boot::{self, Moment};
use crate::engine::{Engine, Limits};
use crate::report::{Code, LaterProgram, Open, Report, Slot, SubImage};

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
        fault_paths: e.fault_paths,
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

fn sp_roots(sp: &[u8], notes: &mut Vec<String>) -> Result<Vec<(u32, String)>, &'static str> {
    if sp.len() < 0x20 {
        return Err("module header is truncated");
    }
    if !sp.starts_with(b"MAIN") {
        return Err("module name does not start with MAIN");
    }
    if sp[11] != 0 {
        return Err("module flag is nonzero");
    }
    let version = u16::from_be_bytes(sp[12..14].try_into().unwrap());
    let kind = u16::from_be_bytes(sp[14..16].try_into().unwrap());
    if (0x009a..0x0100).contains(&version) {
        notes.push(format!(
            "SP module version {version:#06x} is outside the documented ranges"
        ));
    }
    if kind != 0 {
        notes.push(format!(
            "SP module type {kind:#06x} is not the documented normal type"
        ));
    }
    let length = u32::from_be_bytes(sp[0x14..0x18].try_into().unwrap()) as usize;
    let length = if length == 0 {
        notes.push("SP module length is zero; bounded callbacks by the loaded SP size".into());
        sp.len()
    } else if length > sp.len() {
        return Err("module length exceeds the loaded SP size");
    } else {
        length
    };
    let table = u32::from_be_bytes(sp[0x18..0x1c].try_into().unwrap()) as usize;
    if table < 0x20 || table & 1 != 0 || table >= length {
        return Err("callback table offset is outside the module or unaligned");
    }
    let entries = sp[table..length].as_chunks::<2>().0;
    let Some(end) = entries.iter().take(5).position(|raw| *raw == [0, 0]) else {
        return Err(if entries.len() >= 5 {
            "callback table has no zero end mark within four callbacks"
        } else {
            "callback table ends without a zero mark"
        });
    };
    let body = table + 2 * (end + 1);
    entries[..end]
        .iter()
        .enumerate()
        .map(|(i, &raw)| {
            let at = table + usize::from(u16::from_be_bytes(raw));
            if at < body || at & 1 != 0 || at + 1 >= length {
                return Err("callback target is outside the code area or unaligned");
            }
            Ok((SP_BASE + at as u32, format!("disc:sp-usercall{i}")))
        })
        .collect()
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
    analyze_boot(bios, config, &[], 0, sp, 0)
}

/// Discover the supplied disc program bytes at their RAM addresses.
#[must_use]
pub fn analyze_boot(
    bios: &[u8],
    config: Config,
    ip: &[u8],
    ip_entry: u32,
    sp: &[u8],
    sp_entry: u32,
) -> Report {
    analyze_boot_media(bios, config, ip, ip_entry, sp, sp_entry, &|_| None)
}

/// Discover a cartridge boot and its proved Sub startup table versions.
#[must_use]
pub fn analyze_mode1(bios: &[u8], config: Config, sp: &[u8]) -> Report {
    analyze_mode1_cartridge(bios, config, sp, &[])
}

/// Discover Sub startup with command evidence from the cartridge that actually runs.
#[must_use]
pub fn analyze_mode1_cartridge(bios: &[u8], config: Config, sp: &[u8], cart: &[u8]) -> Report {
    analyze_boot_inner(bios, config, (&[], 0), (sp, 0), &|_| None, Some(cart))
}

/// Discover boot and later programs whose Sub loader proves a Mode 1 sector DMA.
/// `data_sector` returns only cooked Mode 1 sectors from the immutable source.
#[must_use]
pub fn analyze_boot_media(
    bios: &[u8],
    config: Config,
    ip: &[u8],
    ip_entry: u32,
    sp: &[u8],
    sp_entry: u32,
    data_sector: &dyn Fn(u32) -> Option<[u8; 2048]>,
) -> Report {
    analyze_boot_inner(
        bios,
        config,
        (ip, ip_entry),
        (sp, sp_entry),
        data_sector,
        None,
    )
}

fn analyze_boot_inner(
    bios: &[u8],
    config: Config,
    (ip, ip_entry): (&[u8], u32),
    (sp, sp_entry): (&[u8], u32),
    data_sector: &dyn Fn(u32) -> Option<[u8; 2048]>,
    cartridge: Option<&[u8]>,
) -> Report {
    let main = M68k::main(Rc::from(bios));
    let roots = vector_roots(&main, false);
    let (eng, rounds) = walk(&main, &roots, Some((0xA0_0000, 0x2_0000, 0x3_FFFF)), config);
    let starts: BTreeSet<u32> = roots.iter().map(|r| r.0).collect();
    let mut z80_failures = Default::default();
    let mut rep = Report {
        main: code_of(&main, &eng, &starts),
        main_data_refs: eng.datarefs(),
        upload_sites: eng.writers.keys().copied().collect(),
        accesses: eng.accesses.clone(),
        rounds,
        ..Report::default()
    };
    if eng
        .accesses
        .iter()
        .any(|a| a.write && (0xA0_0000..0xA1_0000).contains(&a.addr))
    {
        let (sound, _) = walk(
            &main,
            &roots,
            Some((0xA0_0000, 0xA0_0000, 0xA0_FFFF)),
            config,
        );
        (rep.z80_runs, rep.z80_uploads) =
            boot::recover_z80(&main, &sound, bios, None, &mut z80_failures);
        rep.z80_writer_failure_counts = crate::report::Z80ReplayFailureCounts::count(&z80_failures);
        rep.z80_writer_sites.extend(sound.writers.keys().copied());
        rep.z80_candidate_writer_sites.extend(
            rep.z80_uploads
                .iter()
                .flat_map(|u| u.writer_sites.iter().copied()),
        );
    }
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
    let ip_root = (ip_entry < 0x1_0000 && ip_entry as usize + 1 < ip.len() && ip_entry & 1 == 0)
        .then(|| IP_BASE + ip_entry);
    if let Some(pc) = ip_root {
        extended.push((pc, "disc:ip".into()));
    }
    if !rep.main_stubs.is_empty() || ip_root.is_some() {
        let main = M68k::main_with_ip(Rc::from(bios), Rc::from(ip));
        let (extra, _) = walk(&main, &extended, None, config);
        rep.main = code_of(&main, &extra, &extended.iter().map(|r| r.0).collect());
        if let Some(entry) = ip_root {
            let (sound, _) = walk(
                &main,
                &[(entry, "disc:ip".into())],
                Some((0xA0_0000, 0xA0_0000, 0xA0_FFFF)),
                config,
            );
            if !sound.writers.is_empty() {
                let mut failures = Default::default();
                let (runs, mut uploads) =
                    boot::recover_z80(&main, &sound, bios, Some((entry, ip)), &mut failures);
                for up in &mut uploads {
                    up.run += rep.z80_runs.len();
                }
                rep.z80_writer_sites.extend(sound.writers.keys().copied());
                rep.z80_candidate_writer_sites
                    .extend(uploads.iter().flat_map(|u| u.writer_sites.iter().copied()));
                rep.z80_runs.extend(runs);
                rep.z80_uploads.extend(uploads);
                for (site, reasons) in failures {
                    z80_failures.entry(site).or_default().extend(reasons);
                }
                z80_failures.retain(|site, _| !rep.z80_candidate_writer_sites.contains(site));
                rep.z80_writer_failure_counts =
                    crate::report::Z80ReplayFailureCounts::count(&z80_failures);
            }
        }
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
    let start = SP_BASE as usize;
    let resident_len = up.mask[start..]
        .iter()
        .take_while(|&&written| written)
        .count();
    let mut release_roots = sroots.clone();
    if let Ok(roots) = sp_roots(&up.bytes[start..start + resident_len], &mut Vec::new()) {
        release_roots.extend(
            roots
                .into_iter()
                .map(|(pc, name)| (pc, name.replacen("disc:", "bios:", 1))),
        );
    }
    let range = start..start.saturating_add(sp.len());
    if sp.is_empty() || range.end > up.bytes.len() || up.mask[range.clone()].contains(&true) {
        let (seng, _) = walk(&sub, &release_roots, None, config);
        let release = code_of(&sub, &seng, &release_roots.iter().map(|r| r.0).collect());
        if sp.is_empty() || range.end > up.bytes.len() {
            rep.sub = release;
            return rep;
        }
        rep.sub_release = Some(release);
    }
    let sub = {
        let mut bytes = up.bytes.clone();
        let mut mask = up.mask.clone();
        bytes[range.clone()].copy_from_slice(sp);
        mask[range].fill(true);
        match sp_roots(sp, &mut rep.boot_notes) {
            Ok(roots) => sroots.extend(roots),
            Err(reason) => rep
                .boot_notes
                .push(format!("SP callback roots not inferred: {reason}")),
        }
        if sp_entry >= 0x20 && sp_entry & 1 == 0 && (sp_entry as usize) < sp.len() - 1 {
            sroots.push((SP_BASE + sp_entry, "disc:sp-entry".into()));
        }
        if let Some(cart) = cartridge
            && up.moment == Moment::SubRelease
        {
            let startup = M68k::sub(Rc::from(bytes.as_slice()), Rc::from(mask.as_slice()));
            rep.sub_stubs = crate::sub_table::recover(
                &startup,
                &bytes,
                &mask,
                cart,
                &mut rep.sub_stub_counts,
                &mut rep.sub_table_evidence,
            );
            rep.sub_stubs.retain(|&pc, _| {
                let at = pc as usize;
                let new = !mask[at..at + 6].contains(&true);
                if !new {
                    *rep.sub_stub_counts
                        .entry("resident entry overlaps")
                        .or_default() += 1;
                }
                new
            });
            for (&pc, &code) in &rep.sub_stubs {
                let at = pc as usize;
                bytes[at..at + 6].copy_from_slice(&code);
                mask[at..at + 6].fill(true);
                sroots.push((pc, "sub startup entry".into()));
                sroots.push((
                    crate::sub_table::destination(code),
                    "sub startup destination".into(),
                ));
            }
        }
        M68k::sub(Rc::from(bytes), Rc::from(mask))
    };
    let base = crate::sub_table::BASE;
    let watch = (!rep.sub_table_evidence.is_empty()).then_some((base - 3, base, SP_BASE - 1));
    let (seng, _) = walk(&sub, &sroots, watch, config);
    if watch.is_some() {
        let mut lanes = [0u8; (SP_BASE - crate::sub_table::BASE) as usize];
        for access in seng.accesses.iter().filter(|a| a.write && a.addr < SP_BASE) {
            for address in
                access.addr.max(base)..(access.addr + u32::from(access.size)).min(SP_BASE)
            {
                lanes[(address - base) as usize] |= if access.value.is_some() { 1 } else { 2 };
            }
        }
        if seng.truncated {
            lanes.iter_mut().for_each(|lane| *lane |= 4);
        }
        rep.sub_table_evidence.extend_from_slice(&lanes);
    }
    let sstarts: BTreeSet<u32> = sroots.iter().map(|r| r.0).collect();
    rep.sub = code_of(&sub, &seng, &sstarts);
    let sp_roots: Vec<_> = sroots
        .iter()
        .filter(|(_, name)| name.starts_with("disc:sp-"))
        .map(|(pc, _)| *pc)
        .collect();
    if cartridge.is_some() {
        return rep;
    }
    let loads = crate::cdc_load::discover(sp, &rep.sub.instructions, &sp_roots);
    let (Some(first), Some(last)) = (loads.first(), loads.last()) else {
        return rep;
    };
    let lo = first.0.destination_range().start as usize;
    let hi = last.0.destination_range().end as usize;
    let sp_range = SP_BASE as usize..SP_BASE as usize + sp.len();
    if lo < sp_range.end || up.mask[lo..hi].contains(&true) {
        return rep;
    }
    let mut bytes = up.bytes.clone();
    let mut mask = up.mask.clone();
    bytes[sp_range.clone()].copy_from_slice(sp);
    mask[sp_range].fill(true);
    let mut programs = Vec::new();
    for (load, entry) in loads {
        let source = load.source_range();
        let Some(sector) = data_sector((source.start / 2048) as u32) else {
            return rep;
        };
        let start = (source.start % 2048) as usize;
        let range = load.destination_range();
        let range = range.start as usize..range.end as usize;
        let data = sector[start..start + range.len()].to_vec();
        bytes[range.clone()].copy_from_slice(&data);
        mask[range].fill(true);
        sroots.push((entry, "disc:cdc-load".into()));
        programs.push(LaterProgram {
            load,
            entry,
            bytes: data,
        });
    }
    let sub = M68k::sub(Rc::from(bytes), Rc::from(mask));
    let (seng, _) = walk(&sub, &sroots, None, config);
    let starts = sroots.iter().map(|r| r.0).collect();
    let code = code_of(&sub, &seng, &starts);
    let crosses = |boundary: u32| {
        let first = boundary.saturating_sub(u32::from(u8::MAX));
        code.instructions
            .range(first..boundary)
            .any(|(&pc, &len)| pc + u32::from(len) > boundary)
    };
    for program in &programs {
        let range = program.load.destination_range();
        if !code.instructions.contains_key(&program.entry)
            || crosses(range.start as u32)
            || crosses(range.end as u32)
        {
            return rep;
        }
    }
    rep.sub = code;
    rep.later_sub = programs;
    rep
}

#[cfg(test)]
mod sp_tests {
    use super::*;

    #[test]
    fn sp_callback_table_requires_a_bounded_end_mark() {
        let mut sp = [0; 0x40];
        sp[..12].copy_from_slice(b"MAIN       \0");
        sp[0x14..0x18].copy_from_slice(&0x28u32.to_be_bytes());
        sp[0x18..0x1c].copy_from_slice(&0x20u32.to_be_bytes());
        sp[0x20..0x2a].copy_from_slice(&[0, 0x10, 0, 0x10, 0, 0x10, 0, 0x10, 0, 0x10]);
        assert_eq!(
            sp_roots(&sp, &mut Vec::new()),
            Err("callback table ends without a zero mark")
        );
        sp[0x17] = 0x40;
        assert_eq!(
            sp_roots(&sp, &mut Vec::new()),
            Err("callback table has no zero end mark within four callbacks")
        );
        sp[0x29] = 0;
        assert_eq!(sp_roots(&sp, &mut Vec::new()).unwrap().len(), 4);
        sp[0] = b'S';
        assert_eq!(
            sp_roots(&sp, &mut Vec::new()),
            Err("module name does not start with MAIN")
        );
    }

    #[test]
    fn zero_module_length_keeps_bounded_sp_callbacks() {
        let mut sp = [0; 0x40];
        sp[..12].copy_from_slice(b"MAIN       \0");
        sp[12..14].copy_from_slice(&0x0100u16.to_be_bytes());
        sp[0x18..0x1c].copy_from_slice(&0x20u32.to_be_bytes());
        sp[0x20..0x24].copy_from_slice(&[0, 0x10, 0, 0]);
        sp[0x30..0x32].copy_from_slice(&0x4e75u16.to_be_bytes());
        let mut notes = Vec::new();
        assert_eq!(
            sp_roots(&sp, &mut notes).unwrap(),
            [(0x6030, "disc:sp-usercall0".to_string())]
        );
        assert!(notes.iter().any(|note| note.contains("loaded SP size")));
    }
}
