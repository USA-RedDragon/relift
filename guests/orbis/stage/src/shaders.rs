//! PS5 shader discovery from relocated, file-backed DCBs and AGC headers. Only the build
//! handles guest instructions; the runtime selects immutable byte matches.

use super::{BoxError, Program, elf};
use relift_gpu_amdgpu::lower::{Lower, Options, ps5_group_store};
use relift_gpu_amdgpu::{Decode, Inst, Isa, decode::MAX_WORDS};
use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write;

mod graphics;
#[cfg(test)]
mod tests;

#[derive(Default)]
pub(super) struct Shaders {
    compute: Catalog,
    graphics: graphics::Catalog,
}

impl Shaders {
    pub(super) fn discover(
        &mut self,
        p: &Program,
        found: &relift_orbis::Discovered,
    ) -> Result<(), BoxError> {
        if p.ps5 {
            discover(p, &mut self.compute, &mut self.graphics, found)?;
        }
        Ok(())
    }

    pub(super) fn emit(&self, c: &mut String) -> Result<String, BoxError> {
        let (kernels, count) = emit(&self.compute, c)?;
        let (graphics, n) = self.graphics.emit(c)?;
        let indirect = self.graphics.emit_indirect(c)?;
        Ok(format!(
            ".kernels = {kernels}, .kernel_count = {count},\n        .graphics = {graphics}, .graphics_count = {n}{indirect}"
        ))
    }
}

fn word(data: &[u8]) -> u32 {
    u32::from_le_bytes(data[..4].try_into().unwrap())
}

#[derive(Ord, PartialOrd, Eq, PartialEq)]
struct Compute {
    code: Vec<u32>,
    rsrc2: u32,
    mode: u32,
    group_store: bool,
    threads: [u32; 3],
}

struct Kernel {
    source: u64,
    spv: Vec<u32>,
    pair: u32,
    raw: bool,
    first: i32,
    bytes: i32,
}

type Catalog = BTreeMap<Compute, Kernel>;

/// Follow both branch edges. Keep the original bytes for comparison, but
/// substitute one-word stops for unreachable holes in the lowering input.
fn reachable(data: &[u8]) -> Result<(Vec<u32>, Vec<Inst>), String> {
    let isa = Isa::Ps5;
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

/// One unswizzled raw V# in USER_DATA. The lowering gate excludes vector
/// indices and nonzero SOFFSET. Only the immediate offset contributes.
fn buffer_window(program: &[Inst], users: u32) -> Result<(u32, i32, i32), String> {
    let mut quad = None;
    let mut lo = i32::MAX;
    let mut hi = 0;
    for i in program {
        if i.name().starts_with("GLOBAL_") {
            return Err("mixed GLOBAL and V# bindings".into());
        }
        let Some(q) = i.field("SRSRC") else {
            continue;
        };
        let s = 4 * q;
        if !matches!(i.name(), "BUFFER_LOAD_DWORD" | "BUFFER_STORE_DWORD")
            || s + 3 >= users
            || quad.is_some_and(|old| old != s)
        {
            return Err(format!("{}: unsupported V# in s[{s}:{}]", i.name(), s + 3));
        }
        let off = i.field("OFFSET").ok_or("missing V# offset")? as i32;
        if off % 4 != 0 {
            return Err("unaligned V# offset".into());
        }
        quad = Some(s);
        lo = lo.min(off);
        hi = hi.max(off + 4);
    }
    Ok((quad.ok_or("no V#")?, lo, hi - lo))
}

fn wave32_raw_window(program: &[Inst], users: u32, x: u32) -> Result<(u32, i32, i32), String> {
    let [shift, load, wait, store, end] = program else {
        return Err("native wave32 raw copy instruction count".into());
    };
    let reg = shift.field("VDST");
    if shift.name() != "V_LSHLREV_B32"
        || shift.encoding().name != "ENC_VOP2"
        || shift.field("SRC0") != Some(130)
        || shift.field("VSRC1") != Some(0)
        || load.name() != "BUFFER_LOAD_DWORD"
        || store.name() != "BUFFER_STORE_DWORD"
        || load.field("VDATA") != store.field("VDATA")
        || load.field("VDATA") == reg
        || wait.name() != "S_WAITCNT"
        || wait.field("SIMM16") != Some(0)
        || end.name() != "S_ENDPGM"
        || [load, store].into_iter().any(|i| {
            i.field("OFFEN") != Some(1)
                || i.field("VADDR") != reg
                || i.field("SOFFSET") != Some(128)
                || ["IDXEN", "GLC", "SLC", "DLC", "TFE", "LDS"]
                    .into_iter()
                    .any(|f| i.field(f) != Some(0))
        })
    {
        return Err("unproven native wave32 raw copy".into());
    }
    let (quad, first, _) = buffer_window(program, users)?;
    let a = load.field("OFFSET").ok_or("missing load offset")?;
    let b = store.field("OFFSET").ok_or("missing store offset")?;
    let span = 4 * x;
    if a.abs_diff(b) < span {
        return Err("native wave32 raw copy has overlapping spans".into());
    }
    let bytes = a.abs_diff(b) + span;
    Ok((
        quad,
        first,
        i32::try_from(bytes).map_err(|_| "native wave32 raw span too large")?,
    ))
}

fn add(
    catalog: &mut Catalog,
    pc: u64,
    data: &[u8],
    rsrc2: u32,
    mode: u32,
    threads: [u32; 3],
) -> Result<(), String> {
    let (code, program) = reachable(data)?;
    let users = (rsrc2 & 0x3e) >> 1;
    let native = rsrc2 & 0x80 != 0;
    let raw = program.iter().any(|i| i.field("SRSRC").is_some());
    let wave32 = threads != [1, 1, 1];
    if wave32 && (!native || !raw || rsrc2 != 0x88 || !matches!(threads, [2..=64, 1, 1])) {
        return Err("unsupported native wave32 raw launch shape".into());
    }
    let group_store = native && !raw;
    let key = Compute {
        code,
        rsrc2,
        mode,
        group_store,
        threads,
    };
    if let std::collections::btree_map::Entry::Vacant(slot) = catalog.entry(key) {
        let buffer = if wave32 {
            Some(wave32_raw_window(&program, users, threads[0])?)
        } else {
            raw.then(|| buffer_window(&program, users)).transpose()?
        };
        let mut options = if native {
            Options::compute_wave(users, threads, 1, 0)
        } else {
            Options::compute_one(users)
        };
        options.wave64 = native && !wave32;
        options.float_mode = (mode >> 12) as u8;
        options.ieee = mode & 0x800000 != 0;
        let spv = Isa::Ps5
            .lower(&program, &options)
            .map_err(|e| e.to_string())?;
        let (pair, first, bytes) = if group_store {
            let (pair, first) =
                ps5_group_store(&program, users).ok_or("unproven per-group store")?;
            (pair, first, 4)
        } else {
            match buffer {
                Some(span) => span,
                None => window(&program, users)?,
            }
        };
        slot.insert(Kernel {
            source: pc,
            spv,
            pair,
            raw,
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

fn dcb(mut data: &[u8], entries: &mut BTreeSet<(u64, u32, u32)>) {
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
                    && regs[0x228] == 0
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
                    entries.insert((pc, regs[0x213] >> 1, regs[0x212] & 0x8ff000));
                }
            }
            0xc0004900 if h == 0xc0064900 => {}
            _ => return,
        }
    }
}

/// AGC v24 compute metadata: a self-relative SH table, byte extent and
/// stage. The two zero PGM registers are patched at submission, so only a
/// separate relocated code reference can supply the build-time entry.
fn header(loads: &[(u64, &[u8])], addr: u64, pc: u64) -> Option<(usize, u32, u32, [u32; 3])> {
    let h = at(loads, addr)?.get(..96)?;
    if &h[..8] != b"1234\x18\0\0\0" || h[90] != 0 || !pc.is_multiple_of(256) {
        return None;
    }
    let len = word(&h[68..]) as usize;
    if len == 0 || !len.is_multiple_of(4) || at(loads, pc)?.len() < len {
        return None;
    }
    let offset = i64::from_le_bytes(h[32..40].try_into().ok()?);
    let table = addr.checked_add(32)?.checked_add_signed(offset)?;
    let count = usize::from(h[92]);
    let data = at(loads, table)?.get(..count * 8)?;
    let mut regs = BTreeMap::new();
    for pair in data.as_chunks::<8>().0 {
        let reg = word(pair);
        if reg != 0x22a && regs.insert(reg, word(&pair[4..])).is_some() {
            return None;
        }
    }
    for (reg, value) in [(0x208, 1), (0x209, 1), (0x20c, 0), (0x20d, 0), (0x228, 0)] {
        if regs.get(&reg) != Some(&value) {
            return None;
        }
    }
    let rsrc2 = *regs.get(&0x213)?;
    if rsrc2 & !0xbe != 0 || (rsrc2 & 0x3e) > 32 {
        return None;
    }
    let threads = [*regs.get(&0x207)?, 1, 1];
    if threads != [1, 1, 1] && (rsrc2 != 0x88 || !matches!(threads, [2..=64, 1, 1])) {
        return None;
    }
    Some((len, rsrc2, regs.get(&0x212)? & 0x8ff000, threads))
}

/// Resolve adjacent header and code pointer slots after ELF relocation.
/// A marker alone, or even a complete unreferenced header, is insufficient.
fn referenced(p: &Program, loads: &[(u64, &[u8])], catalog: &mut Catalog) {
    let Some(dynamic) = &p.elf.dynamic else {
        return;
    };
    let slots: BTreeSet<_> = dynamic
        .rela
        .iter()
        .filter(|r| r.kind == elf::r::RELATIVE && r.sym == 0)
        .filter_map(|r| r.offset.checked_add(p.bias))
        .collect();
    for slot in &slots {
        let Some(pair) = at(loads, *slot).and_then(|d| d.get(..16)) else {
            continue;
        };
        if !slots.contains(&(slot + 8)) {
            continue;
        }
        let addr = u64::from_le_bytes(pair[..8].try_into().unwrap());
        let pc = u64::from_le_bytes(pair[8..].try_into().unwrap());
        if let Some((len, rsrc2, mode, threads)) = header(loads, addr, pc)
            && let Some(code) = at(loads, pc).and_then(|d| d.get(..len))
            && let Err(e) = add(catalog, pc, code, rsrc2, mode, threads)
        {
            eprintln!("warning: PS5 gfx10.3 compute at {pc:#x} omitted: {e}");
        }
    }
}

fn discover(
    p: &Program,
    catalog: &mut Catalog,
    graphics: &mut graphics::Catalog,
    found: &relift_orbis::Discovered,
) -> Result<(), BoxError> {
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
    graphics.discover(&loads, found);
    referenced(p, &loads, catalog);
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
    for (pc, users, mode) in entries {
        if let Some(data) = at(&loads, pc)
            && let Err(e) = add(catalog, pc, data, users << 1, mode, [1, 1, 1])
        {
            eprintln!("warning: PS5 gfx10.3 compute at {pc:#x} omitted: {e}");
        }
    }
    Ok(())
}

fn emit(catalog: &Catalog, c: &mut String) -> Result<(&'static str, usize), BoxError> {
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
            "    {{ .code = code{i}, .code_bytes = sizeof code{i}, .spv = spv{i}, .spv_bytes = sizeof spv{i}, .rsrc2 = {:#x}, .rsrc1_mode = {:#x}, .source = {:#x}ull, .pointer_pair = {}, .raw_buffer = {}, .displacement = {}, .bytes = {}, .group_store = {}, .threads = {{ {}, {}, {} }} }},",
            key.rsrc2,
            key.mode,
            k.source,
            k.pair + 1,
            k.raw,
            k.first,
            k.bytes,
            key.group_store,
            key.threads[0],
            key.threads[1],
            key.threads[2]
        )?;
    }
    writeln!(c, "static const rl_orbis_compute kernels[] = {{\n{rows}}};")?;
    Ok(("kernels", catalog.len()))
}
