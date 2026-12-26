//! PS5 compute discovery from relocated, file-backed DCBs. Only the build
//! handles guest instructions; the runtime selects immutable byte matches.

use super::{BoxError, Program, elf};
use relift_gpu_amdgpu::lower::{Lower, Options};
use relift_gpu_amdgpu::{Decode, Inst, Isa, decode::MAX_WORDS};
use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write;

#[cfg(test)]
mod tests;

fn word(data: &[u8]) -> u32 {
    u32::from_le_bytes(data[..4].try_into().unwrap())
}

#[derive(Ord, PartialOrd, Eq, PartialEq)]
struct Compute {
    code: Vec<u32>,
    users: u32,
}

struct Kernel {
    source: u64,
    spv: Vec<u32>,
    pair: u32,
    first: i32,
    bytes: i32,
}

type Catalog = BTreeMap<Compute, Kernel>;

/// Follow both branch edges. Keep the original bytes for comparison, but
/// substitute one-word stops for unreachable holes in the lowering input.
fn reachable(data: &[u8]) -> Result<(Vec<u32>, Vec<Inst>), String> {
    let isa = Isa::Gfx10_3;
    let mut pending = BTreeSet::from([0usize]);
    let mut program = Vec::new();
    let mut end = 0;
    while let Some(at) = pending.pop_first() {
        if at < end || at >= data.len() / 4 {
            return Err(format!(
                "branch or fallthrough outside file-backed code or inside an instruction at word {at}"
            ));
        }
        if at > end {
            program.resize(program.len() + at - end, isa.decode(&[0xbf810000]).unwrap());
        }
        let mut raw = [0; MAX_WORDS];
        let n = MAX_WORDS.min(data.len() / 4 - at);
        for (w, b) in raw.iter_mut().zip(data[4 * at..].as_chunks::<4>().0.iter()) {
            *w = word(b);
        }
        let i = isa
            .decode(&raw[..n])
            .map_err(|e| format!("word {at}: {e}"))?;
        end = at + i.words();
        program.push(i);
        match i.name() {
            "S_ENDPGM" => continue,
            "S_SETPC_B64" | "S_SWAPPC_B64" => {
                return Err(format!("unresolved {} at word {at}", i.name()));
            }
            name if name == "S_BRANCH" || name.starts_with("S_CBRANCH_") => {
                let delta =
                    i.field("SIMM16")
                        .ok_or_else(|| format!("unsupported {name}"))? as i16;
                if delta < 0 {
                    return Err(format!("unsupported backward {name} at word {at}"));
                }
                pending.insert(end + delta as usize);
                if name == "S_BRANCH" {
                    continue;
                }
            }
            _ => {}
        }
        pending.insert(end);
    }
    Ok((
        data[..4 * end]
            .as_chunks::<4>()
            .0
            .iter()
            .copied()
            .map(u32::from_le_bytes)
            .collect(),
        program,
    ))
}

/// Binding 0 carries all USER_SGPR words. Binding 1 spans the dwords
/// addressed through one live scalar pair plus signed offsets. For a single
/// work-item v0 starts at zero; reject any write that could change it.
fn window(program: &[Inst], users: u32) -> Result<(u32, i32, i32), String> {
    let mut pair = None;
    let mut lo = i32::MAX;
    let mut hi = i32::MIN;
    for i in program {
        let name = i.name();
        if matches!(name, "V_MOV_B32" | "GLOBAL_LOAD_DWORD") && i.field("VDST") == Some(0) {
            return Err(format!("{name}: dynamic v0 offset"));
        }
        if matches!(name, "GLOBAL_STORE_DWORD" | "GLOBAL_LOAD_DWORD") {
            let s = i
                .field("SADDR")
                .ok_or_else(|| format!("{name}: missing SADDR"))?;
            if s + 1 >= users
                || s % 2 != 0
                || i.field("ADDR") != Some(0)
                || pair.is_some_and(|old| old != s)
            {
                return Err(format!(
                    "{name}: expected a single USER_SGPR pointer pair and v0"
                ));
            }
            pair = Some(s);
            let off = ((i.field("OFFSET").unwrap() << 20) as i32) >> 20;
            if off % 4 != 0 {
                return Err(format!("{name}: unaligned offset"));
            }
            lo = lo.min(off);
            hi = hi.max(off + 4);
        }
    }
    let s = pair.ok_or("no supported GLOBAL pointer")?;
    Ok((s, lo, hi - lo))
}

fn add(catalog: &mut Catalog, pc: u64, data: &[u8], users: u32) -> Result<(), String> {
    let (code, program) = reachable(data)?;
    let key = Compute { code, users };
    if let std::collections::btree_map::Entry::Vacant(slot) = catalog.entry(key) {
        if let Some(i) = program.iter().find(|i| i.field("SRSRC").is_some()) {
            let s = i.field("SRSRC").unwrap() * 4;
            return Err(format!("{}: unsupported V# in s[{s}:{}]", i.name(), s + 3));
        }
        let spv = Isa::Gfx10_3
            .lower(&program, &Options::compute_one(users))
            .map_err(|e| e.to_string())?;
        let (pair, first, bytes) = window(&program, users)?;
        slot.insert(Kernel {
            source: pc,
            spv,
            pair,
            first,
            bytes,
        });
    }
    Ok(())
}

fn at<'a>(loads: &[(u64, &'a [u8])], addr: u64) -> Option<&'a [u8]> {
    loads.iter().find_map(|&(start, data)| {
        data.get(usize::try_from(addr.checked_sub(start)?).ok()?..)
            .filter(|x| !x.is_empty())
    })
}

fn dcb(mut data: &[u8], entries: &mut BTreeSet<(u64, u32)>) {
    let mut regs = [0u32; 0x400];
    while data.len() >= 8 {
        let h = word(data);
        let len = (((h >> 16) & 0x3fff) as usize + 2) * 4;
        let Some((packet, rest)) = data.split_at_checked(len) else {
            return;
        };
        data = rest;
        match h & 0xc000ffff {
            0xc0007602 => {
                let r = (word(&packet[4..]) & 0xffff) as usize;
                let Some(dst) = regs.get_mut(r..r + len / 4 - 2) else {
                    return;
                };
                for (reg, value) in dst.iter_mut().zip(packet[8..].as_chunks::<4>().0.iter()) {
                    *reg = word(value);
                }
            }
            0xc0001502 if h == 0xc0031502 => {
                if regs[0x20d] <= 255
                    && regs[0x212] & 0x8ff000 == 0x8f0000
                    && regs[0x213] & !0x3e == 0
                    && regs[0x213] <= 32
                    && regs[0x207..0x20a] == [1, 1, 1]
                    && packet[4..16]
                        .as_chunks::<4>()
                        .0
                        .iter()
                        .all(|x| word(x) == 1)
                    && word(&packet[16..]) & !4 == 0x8001
                {
                    let pc = (u64::from(regs[0x20d]) << 40) | (u64::from(regs[0x20c]) << 8);
                    entries.insert((pc, regs[0x213] >> 1));
                }
            }
            0xc0004900 if h == 0xc0064900 => {}
            _ => return,
        }
    }
}

fn discover(p: &Program) -> Result<Catalog, BoxError> {
    let mut catalog = Catalog::new();
    if !p.ps5 {
        return Ok(catalog);
    }
    let mut loads = Vec::new();
    for s in &p.elf.segments {
        if matches!(s.kind, elf::PT_LOAD | elf::PT_SCE_RELRO) && s.filesz != 0 {
            let addr = s.vaddr.checked_add(p.bias).ok_or("invalid load")?;
            let off = usize::try_from(addr.checked_sub(p.base).ok_or("invalid base")?)?;
            let data = p
                .image
                .get(off..)
                .and_then(|x| x.get(..usize::try_from(s.filesz).ok()?))
                .ok_or("invalid file-backed load")?;
            loads.push((addr, data));
        }
    }
    let mut entries = BTreeSet::new();
    let mut seen = BTreeSet::new();
    for &(_, data) in &loads {
        for d in data.windows(13).step_by(4) {
            if d[12] != 0 || d[0] & 3 != 0 {
                continue;
            }
            let count = word(&d[8..]);
            if !(5..=0xfffff).contains(&count) {
                continue;
            }
            let addr = u64::from_le_bytes(d[..8].try_into()?);
            if let Some(buf) = at(&loads, addr).and_then(|b| b.get(..count as usize * 4))
                && word(buf) & 0xc000ffff == 0xc0007602
                && seen.insert((addr, count))
            {
                dcb(buf, &mut entries);
            }
        }
    }
    for (pc, users) in entries {
        if let Some(data) = at(&loads, pc)
            && let Err(e) = add(&mut catalog, pc, data, users)
        {
            eprintln!("warning: PS5 gfx10.3 compute at {pc:#x} omitted: {e}");
        }
    }
    Ok(catalog)
}

pub(super) fn emit(p: &Program, c: &mut String) -> Result<(&'static str, usize), BoxError> {
    let catalog = discover(p)?;
    if catalog.is_empty() {
        return Ok(("NULL", 0));
    }
    c.push_str("#include \"compute.h\"\n");
    let mut rows = String::new();
    for (i, (key, k)) in catalog.iter().enumerate() {
        for (name, words) in [("code", &key.code), ("spv", &k.spv)] {
            writeln!(c, "static const uint32_t {name}{i}[] = {{")?;
            for chunk in words.chunks(8) {
                for w in chunk {
                    write!(c, "0x{w:08x},")?;
                }
                c.push('\n');
            }
            c.push_str("};\n");
        }
        writeln!(
            rows,
            "    {{ .code = code{i}, .code_bytes = sizeof code{i}, .spv = spv{i}, .spv_bytes = sizeof spv{i}, .user_sgprs = {}, .source = {:#x}ull, .pointer_pair = {}, .displacement = {}, .bytes = {} }},",
            key.users,
            k.source,
            k.pair + 1,
            k.first,
            k.bytes
        )?;
    }
    writeln!(c, "static const rl_orbis_compute kernels[] = {{\n{rows}}};")?;
    Ok(("kernels", catalog.len()))
}
