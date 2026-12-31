//! PS5 shader discovery from relocated, file-backed DCBs and AGC headers. Only the build
//! handles guest instructions; the runtime selects immutable byte matches.

use super::{BoxError, Program, elf};
use relift_gpu_amdgpu::lower::{
    Lower, Options, ps5_global_integer_qword, ps5_group_store, ps5_raw_lane_copy_window,
};
use relift_gpu_amdgpu::{Decode, Inst, Isa, decode::MAX_WORDS};
use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write;

mod anchor;
mod checkpoint;
mod gfx7;
mod graphics;
#[cfg(feature = "fast-aot-catalog")]
pub use graphics::fast_aot;
#[cfg(feature = "pix1-catalog")]
pub use graphics::pix1;
#[cfg(any(test, feature = "checked-pixel-rows"))]
pub use graphics::{CheckedSampler, emit_checked_sampler};
mod indexed_buffer;
mod recipe;
mod width;
use anchor::{live_view_root, typed_store_root};
use width::{Widths, header};
#[cfg(test)]
mod tests;

#[derive(Default)]
pub(super) struct Shaders {
    compute: Catalog,
    refused: BTreeMap<Compute, Refusal>,
    widths: Widths,
    graphics: graphics::Catalog,
    ci: gfx7::Catalog,
    warnings: Vec<String>,
    saved: Option<checkpoint::Snapshot>,
}

#[derive(PartialEq)]
enum Refusal {
    Decode,
    Translation,
    NoDirectStoreRoot,
    NoLiveViewRoot(&'static str),
    BoundedRaw,
}

impl Shaders {
    /// Distinct exact live candidates after legacy admission, across all modules.
    pub(super) fn live_summary(&self) -> String {
        if let Some(saved) = &self.saved {
            return saved.summary.clone();
        }
        let admitted = self.compute.values().filter(|k| k.view_abi != 0).count();
        let count = |reason| self.refused.values().filter(|r| **r == reason).count();
        let direct = count(Refusal::NoDirectStoreRoot);
        let mut causes = BTreeMap::new();
        for reason in self.refused.values() {
            if let Refusal::NoLiveViewRoot(cause) = reason {
                *causes.entry(*cause).or_insert(0usize) += 1;
            }
        }
        let live: usize = causes.values().sum();
        let bounded = count(Refusal::BoundedRaw);
        let translated = admitted + direct + live + bounded;
        let mut summary = format!(
            "PS5 live views: translated={translated} admitted={admitted} no_direct_store_root={direct} no_live_view_root={live} bounded_raw_not_admitted={bounded} refused_translation={} refused_decode={}",
            count(Refusal::Translation),
            count(Refusal::Decode)
        );
        for (cause, n) in causes {
            write!(summary, " root_{cause}={n}").unwrap();
        }
        summary
    }

    pub(super) fn discover(
        &mut self,
        p: &Program,
        found: &relift_orbis::Discovered,
    ) -> Result<(), BoxError> {
        if p.ps5 {
            discover(p, self, Some(found))?;
        } else {
            self.ci.discover(p, &mut self.compute)?;
        }
        Ok(())
    }

    pub(super) fn width_witness(&self) -> Result<Vec<u8>, BoxError> {
        if let Some(saved) = &self.saved {
            return Ok(saved.widths.clone());
        }
        self.widths.emit()
    }

    pub(super) fn has_trig(&self) -> bool {
        self.saved
            .as_ref()
            .map_or_else(|| self.graphics.has_trig(), |s| s.trig)
    }

    pub(super) fn has_cos_table(&self) -> bool {
        if let Some(saved) = &self.saved {
            return saved.cos;
        }
        self.graphics.has_trig()
            || self
                .compute
                .values()
                .any(|k| k.table_abi == relift_gpu_amdgpu::lower::PS5_COS_TABLE_ABI)
    }

    pub(super) fn emit(&self, c: &mut String) -> Result<String, BoxError> {
        if let Some(saved) = &self.saved {
            c.push_str(&saved.source);
            return Ok(saved.bindings.clone());
        }
        let (kernels, count) = emit(&self.compute, c)?;
        let (graphics, n) = if self.ci.is_empty() {
            self.graphics.emit(c)?
        } else {
            self.ci.emit(c)?
        };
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
    dx10: bool,
    group_store: bool,
    threads: [u32; 3],
    wave64: bool,
}

#[derive(Clone, Copy, Eq, PartialEq)]
enum RootKind {
    Pointer,
    TypedBuffer,
}

struct Kernel {
    source: u64,
    spv: Vec<u32>,
    pair: u32,
    raw: bool,
    first: i32,
    anchor_bytes: u32,
    root: RootKind,
    indexed: Vec<indexed_buffer::Binding>,
    second: Option<anchor::Read>,
    bytes: i32,
    group_stride: u32,
    recipe: Option<recipe::Recipe>,
    /// Read-only snapshots of the proven scalar-load range and tiled image.
    image_read: Option<relift_gpu_amdgpu::cfg::compute::ImageDescriptor>,
    image_store: Option<relift_gpu_amdgpu::cfg::compute::ImageDescriptor>,
    image_store_1d: bool,
    typed_grid: bool,
    view_abi: u32,
    table_abi: u32,
}

impl Kernel {
    fn new(source: u64, spv: Vec<u32>, bytes: i32) -> Self {
        Self {
            source,
            spv,
            pair: 0,
            raw: false,
            first: 0,
            anchor_bytes: 0,
            root: RootKind::Pointer,
            indexed: Vec::new(),
            second: None,
            bytes,
            group_stride: 0,
            recipe: None,
            image_read: None,
            image_store: None,
            image_store_1d: false,
            typed_grid: false,
            view_abi: 0,
            table_abi: 0,
        }
    }
}

type Catalog = BTreeMap<Compute, Kernel>;

/// Assume ordinary PS5 launches have no system debugger (GAPS.md). RDNA 2
/// §3.4 and SOPP 23: STATUS.COND_DBG_SYS is read-only and clear under this
/// assumption. Keep the word position and specialize only decoded opcodes.
struct OrdinaryLaunch;

impl Decode for OrdinaryLaunch {
    fn decode(&self, words: &[u32]) -> Result<Inst, relift_gpu_amdgpu::Error> {
        let i = Isa::Ps5.decode(words)?;
        if i.name() == "S_CBRANCH_CDBGSYS" {
            Isa::Ps5.decode(&[0xbf800000])
        } else {
            Ok(i)
        }
    }
}

fn ordinary_launch(rsrc1: u32, rsrc2: u32) -> Result<(), &'static str> {
    if rsrc1 & (1 << 20) != 0 {
        return Err("unsupported PGM_RSRC1.PRIV");
    }
    if rsrc1 & (1 << 22) != 0 {
        return Err("unsupported PGM_RSRC1.DEBUG_MODE");
    }
    if rsrc2 & (1 << 6) != 0 {
        return Err("unsupported PGM_RSRC2.TRAP_PRESENT");
    }
    Ok(())
}

/// Follow both remaining branch edges. Keep the original bytes for comparison, but
/// substitute one-word stops for unreachable holes in the lowering input.
fn reachable(data: &[u8]) -> Result<(Vec<u32>, Vec<Inst>), String> {
    let isa = OrdinaryLaunch;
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
            name if name.starts_with("S_CBRANCH_CDBG") => {
                return Err(format!("unsupported {name} at word {at}"));
            }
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

/// A straight-line store stream through the unmodified first user pair.
/// Keep the zero-offset root; the live shader checks each lane's address.
fn direct_store_root(program: &[Inst], users: u32, table_abi: u32) -> Option<(u32, i32)> {
    let cos = table_abi == relift_gpu_amdgpu::lower::PS5_COS_TABLE_ABI;
    let mut base = false;
    for i in program {
        match i.name() {
            "GLOBAL_STORE_DWORD" if i.field("SADDR") == Some(0) && i.field("LDS") == Some(0) => {
                base |= i.field("OFFSET") == Some(0);
            }
            "V_COS_F32" | "V_RSQ_F32" if cos => {}
            "GLOBAL_LOAD_DWORD"
                if cos
                    && users >= 2
                    && i.field("SADDR") == Some(0)
                    && i.field("OFFSET") == Some(0)
                    && i.field("LDS") == Some(0) => {}
            _ if ps5_global_integer_qword(i)
                && users >= 2
                && i.field("SADDR") == Some(0)
                && i.field("OFFSET") == Some(0)
                && i.field("LDS") == Some(0) =>
            {
                base = true;
            }
            "S_ENDPGM" | "S_WAITCNT" | "S_WAITCNT_VSCNT" | "DS_WRITE_B32" | "DS_READ_B32"
            | "DS_BPERMUTE_B32" | "V_MOV_B32" => {}
            _ if i.encoding().name == "ENC_VOP2" => {}
            _ => return None,
        }
    }
    base.then_some((0, 0))
}

fn translate_live(pc: u64, program: &[Inst], options: &Options) -> Result<Kernel, Refusal> {
    let users = options.user_sgprs;
    let qword_root = if program.iter().any(ps5_global_integer_qword) {
        Some(direct_store_root(program, users, 0).ok_or(Refusal::NoDirectStoreRoot)?)
    } else {
        None
    };
    let (spv, table_abi) = relift_gpu_amdgpu::lower::lower_ps5_live_v2_with_table(program, options)
        .map_err(|_| Refusal::Translation)?;
    let (mut image_read, mut image_store) = (None, None);
    let mut image_store_1d = false;
    if program
        .iter()
        .any(|i| matches!(i.name(), "IMAGE_LOAD" | "IMAGE_STORE"))
    {
        use relift_gpu_amdgpu::cfg::compute::{ImageAccess, program_image_bindings};
        let plan = program_image_bindings(program, users).map_err(|_| Refusal::Translation)?;
        for binding in plan.bindings {
            let entry = match binding.access {
                ImageAccess::Read2d => &mut image_read,
                ImageAccess::Write3d => &mut image_store,
                ImageAccess::Write1d => {
                    image_store_1d = true;
                    &mut image_store
                }
            };
            if entry.replace(binding.descriptor).is_some() {
                return Err(Refusal::Translation);
            }
        }
        if let (Some(r), Some(w)) = (image_read, image_store)
            && r.user_pair != w.user_pair
        {
            return Err(Refusal::NoLiveViewRoot("images_with_distinct_scalar_roots"));
        }
    }
    let image_root = image_read.or(image_store);
    let raw = program.iter().any(|i| i.field("SRSRC").is_some());
    let typed = program
        .iter()
        .any(|i| i.name() == "BUFFER_STORE_FORMAT_XYZW");
    if typed && image_root.is_some() {
        return Err(Refusal::Translation);
    }
    let mut indexed = Vec::new();
    let (root, second) = if typed {
        (
            anchor::Read {
                pair: typed_store_root(program, users).map_err(Refusal::NoLiveViewRoot)?,
                offset: 0,
                bytes: 0,
            },
            None,
        )
    } else if let Some(image) = image_root {
        let other_user_range = program.iter().any(|i| {
            i.name().starts_with("S_LOAD_DWORD")
                && i.field("SBASE").is_some_and(|s| {
                    let pair = 2 * s;
                    pair < users && pair != u32::from(image.user_pair)
                })
        });
        if other_user_range {
            return Err(Refusal::NoLiveViewRoot("image_with_second_scalar_range"));
        }
        (
            anchor::Read {
                pair: u32::from(image.user_pair),
                offset: image.load_offset as i32,
                bytes: 4 * u32::from(image.load_words),
            },
            None,
        )
    } else if !raw {
        let (pair, first) = qword_root
            .or_else(|| direct_store_root(program, users, table_abi))
            .ok_or(Refusal::NoDirectStoreRoot)?;
        (
            anchor::Read {
                pair,
                offset: first,
                bytes: 0,
            },
            None,
        )
    } else {
        let previous = if buffer_window(program, users).is_err() {
            live_view_root(program, users).map_err(Refusal::NoLiveViewRoot)
        } else {
            Err(Refusal::BoundedRaw)
        };
        match previous {
            Ok(roots) => roots,
            Err(reason) => {
                indexed = indexed_buffer::prove(program, users).map_err(Refusal::NoLiveViewRoot)?;
                let first = indexed.first().ok_or(reason)?;
                (
                    anchor::Read {
                        pair: first.pair,
                        offset: 0,
                        bytes: 0,
                    },
                    None,
                )
            }
        }
    };
    Ok(Kernel {
        indexed,
        pair: root.pair,
        raw,
        first: root.offset,
        anchor_bytes: root.bytes,
        second,
        root: if typed {
            RootKind::TypedBuffer
        } else {
            RootKind::Pointer
        },
        image_read,
        image_store,
        image_store_1d,
        typed_grid: typed && anchor::typed_grid(program, options).is_ok(),
        view_abi: 2,
        table_abi,
        ..Kernel::new(pc, spv, 0)
    })
}

fn add_live(
    catalog: &mut Catalog,
    refused: &mut BTreeMap<Compute, Refusal>,
    pc: u64,
    h: &width::Header<'_>,
    options: &Options,
) {
    const DX10: u32 = 1 << 21;
    let program = ordinary_launch(h.rsrc1, h.rsrc2)
        .map_err(str::to_owned)
        .and_then(|()| reachable(h.code))
        .map(|(_, program)| program)
        .map_err(|_| Refusal::Decode);
    let dx10 = program.as_ref().is_ok_and(|p| {
        p.iter()
            .any(relift_gpu_amdgpu::lower::ps5_compute_sdwa_clamp)
    });
    let mode_mask = 0x8ff000 | if dx10 { DX10 } else { 0 };
    let key = Compute {
        code: h
            .code
            .as_chunks::<4>()
            .0
            .iter()
            .copied()
            .map(u32::from_le_bytes)
            .collect(),
        rsrc2: h.rsrc2,
        mode: h.rsrc1 & mode_mask,
        dx10,
        group_store: false,
        threads: h.threads,
        wave64: options.wave64,
    };
    if !refused.contains_key(&key)
        && let std::collections::btree_map::Entry::Vacant(slot) = catalog.entry(key)
    {
        let options = Options {
            compute_sdwa_dx10_clamp: dx10.then_some(h.rsrc1 & DX10 != 0),
            ..options.clone()
        };
        match program.and_then(|p| translate_live(pc, &p, &options)) {
            Ok(kernel) => {
                slot.insert(kernel);
            }
            Err(reason) => {
                refused.insert(slot.into_key(), reason);
            }
        }
    }
}

fn add(
    catalog: &mut Catalog,
    pc: u64,
    data: &[u8],
    rsrc2: u32,
    mode: u32,
    threads: [u32; 3],
    header: Option<width::Extent>,
) -> Result<(), String> {
    ordinary_launch(mode, rsrc2)?;
    let mode = mode & 0x8ff000;
    let (mut code, program) = reachable(&data[..header.as_ref().map_or(data.len(), |h| h.bytes)])?;
    if let Some(h) = &header {
        code.extend(
            data[code.len() * 4..h.bytes]
                .as_chunks::<4>()
                .0
                .iter()
                .copied()
                .map(u32::from_le_bytes),
        );
    }
    let declared = header.and_then(|h| h.wave64);
    let users = (rsrc2 & 0x3e) >> 1;
    let native = rsrc2 & 0x80 != 0;
    let raw = program.iter().any(|i| i.field("SRSRC").is_some());
    let multi_lane = threads != [1, 1, 1];
    if multi_lane && (!native || !raw || rsrc2 != 0x88 || !matches!(threads, [2..=64, 1, 1])) {
        return Err("unsupported native raw launch shape".into());
    }
    let group_store = native && !raw;
    let widths: &[bool] = match (multi_lane, threads[0]) {
        (true, 2..=32) => &[false, true],
        (true, _) => &[false],
        (false, _) if native => &[true],
        (false, _) => &[false],
    };
    if let Some(wide) = declared
        && !widths.contains(&wide)
    {
        return Err(format!(
            "unsupported header wave{} launch shape",
            if wide { 64 } else { 32 }
        ));
    }
    for &wave64 in widths {
        if declared.is_some_and(|wide| wide != wave64) {
            continue;
        }
        let key = Compute {
            code: code.clone(),
            rsrc2,
            mode,
            dx10: false,
            group_store,
            threads,
            wave64,
        };
        let std::collections::btree_map::Entry::Vacant(slot) = catalog.entry(key) else {
            continue;
        };
        let recipe = if wave64 && native && raw && !multi_lane && declared == Some(true) {
            recipe::build(&program, users)
        } else {
            None
        };

        let (buffer, group_stride) = if let Some((quad, first, bytes, _)) = &recipe {
            (Some((*quad, *first, *bytes)), 0)
        } else if multi_lane {
            let proof = ps5_raw_lane_copy_window(&program, users, threads[0])?;
            (
                Some((proof.quad, proof.first, proof.bytes)),
                proof.group_stride,
            )
        } else {
            (raw.then(|| buffer_window(&program, users)).transpose()?, 0)
        };
        if wave64
            && raw
            && !multi_lane
            && recipe.is_none()
            && !relift_gpu_amdgpu::lower::ps5_single_lane_raw_copy(&program, users)
        {
            return Err("unsupported wave64 workgroup program".into());
        }
        let mut options = if native {
            Options::compute_wave(users, threads, 1, 0)
        } else {
            Options::compute_one(users)
        };
        options.wave64 = wave64;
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
            pair,
            raw,
            first,
            group_stride,
            recipe: recipe.map(|(_, _, _, ops)| ops),
            ..Kernel::new(pc, spv, bytes)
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
                    entries.insert((pc, regs[0x213] >> 1, regs[0x212]));
                }
            }
            0xc0004900 if h == 0xc0064900 => {}
            _ => return,
        }
    }
}

fn add_header(catalog: &mut Catalog, pc: u64, h: &width::Header<'_>) -> Result<(), String> {
    add(
        catalog,
        pc,
        h.code,
        h.rsrc2,
        h.rsrc1,
        h.threads,
        Some(width::Extent {
            bytes: h.code.len(),
            wave64: h.wave64,
        }),
    )
}

/// Resolve adjacent header and code pointer slots after ELF relocation.
/// A marker alone, or even a complete unreferenced header, is insufficient.
fn referenced(
    p: &Program,
    loads: &[(u64, &[u8])],
    catalog: &mut Catalog,
    refused: &mut BTreeMap<Compute, Refusal>,
    widths: &mut Widths,
    warnings: &mut Vec<String>,
) {
    let Some(dynamic) = &p.elf.dynamic else {
        return;
    };
    let slots: BTreeSet<_> = dynamic
        .rela
        .iter()
        .filter(|r| r.kind == elf::r::RELATIVE && r.sym == 0)
        .filter_map(|r| r.offset.checked_add(p.bias))
        .collect();
    let mut headers = Vec::new();
    for slot in &slots {
        let Some(pair) = at(loads, *slot).and_then(|d| d.get(..16)) else {
            continue;
        };
        if !slots.contains(&(slot + 8)) {
            continue;
        }
        let addr = u64::from_le_bytes(pair[..8].try_into().unwrap());
        let pc = u64::from_le_bytes(pair[8..].try_into().unwrap());
        let Some(h) = header(loads, addr, pc) else {
            continue;
        };
        widths.insert(pc, &h);
        let live = h.live_options();
        if h.legacy() || live.is_some() {
            headers.push((pc, h, live));
        }
    }
    for (pc, mut h, live) in headers {
        if h.legacy() {
            h.wave64 = widths.resolve(pc, h.code);
            match add_header(catalog, pc, &h) {
                Ok(()) => continue,
                Err(e) if live.is_none() => {
                    warn(
                        warnings,
                        format!("warning: PS5 gfx10.3 compute at {pc:#x} omitted: {e}"),
                    );
                }
                Err(_) => {}
            }
        }
        if let Some(options) = live {
            add_live(catalog, refused, pc, &h, &options);
        }
    }
}

fn add_dcb(
    catalog: &mut Catalog,
    pc: u64,
    data: &[u8],
    users: u32,
    mode: u32,
    widths: &Widths,
) -> Result<(), String> {
    add(
        catalog,
        pc,
        data,
        users << 1,
        mode,
        [1, 1, 1],
        widths.at_entry(pc, data)?,
    )
}

fn warn(warnings: &mut Vec<String>, message: String) {
    eprintln!("{message}");
    warnings.push(message);
}

type FileLoads<'a> = Vec<(u64, &'a [u8])>;

fn file_loads(p: &Program) -> Result<FileLoads<'_>, BoxError> {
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
    Ok(loads)
}

fn discover(
    p: &Program,
    shaders: &mut Shaders,
    found: Option<&relift_orbis::Discovered>,
) -> Result<(), BoxError> {
    let loads = file_loads(p)?;
    let Shaders {
        compute: catalog,
        refused,
        graphics,
        widths,
        warnings,
        ..
    } = shaders;
    if let Some(found) = found {
        graphics.discover(&loads, found);
    } else {
        graphics.whole(&loads);
    }
    referenced(p, &loads, catalog, refused, widths, warnings);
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
            && let Err(e) = add_dcb(catalog, pc, data, users, mode, widths)
        {
            warn(
                warnings,
                format!("warning: PS5 gfx10.3 compute at {pc:#x} omitted: {e}"),
            );
        }
    }
    Ok(())
}

fn emit(catalog: &Catalog, c: &mut String) -> Result<(&'static str, usize), BoxError> {
    if catalog.is_empty() {
        return Ok(("NULL", 0));
    }
    c.push_str("#include \"compute.h\"\n");
    if catalog
        .values()
        .any(|k| k.table_abi == relift_gpu_amdgpu::lower::PS5_COS_TABLE_ABI)
    {
        c.push_str("extern const uint8_t rl_orbis_cos_table[];\nextern size_t ZSTD_decompress(void *, size_t, const void *, size_t);\n");
    }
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
        let recipe = if let Some(ops) = &k.recipe {
            writeln!(c, "static const rl_orbis_recipe_op recipe{i}[] = {{")?;
            for [op, a, b] in ops {
                writeln!(
                    c,
                    "    {{ {}, {a}u, {b}u }},",
                    [
                        "RL_ORBIS_RECIPE_CONST",
                        "RL_ORBIS_RECIPE_USER",
                        "RL_ORBIS_RECIPE_BITSET1",
                        "RL_ORBIS_RECIPE_COPY"
                    ][*op as usize]
                )?;
            }
            c.push_str("};\n");
            format!(", .recipe = recipe{i}, .recipe_count = {}", ops.len())
        } else {
            String::new()
        };
        let mut view = if k.view_abi == 0 {
            String::new()
        } else {
            format!(", .view_abi = {}", k.view_abi)
        };
        if k.table_abi != 0 {
            write!(view, ", .table_abi = {}", k.table_abi)?;
        }
        if k.table_abi == relift_gpu_amdgpu::lower::PS5_COS_TABLE_ABI {
            write!(
                view,
                ", .cos_table_zstd = rl_orbis_cos_table, .cos_table_zstd_size = {}, .cos_table_decode = ZSTD_decompress",
                super::COS_ZSTD.len()
            )?;
        }
        if k.root == RootKind::TypedBuffer {
            view.push_str(", .root_kind = RL_ORBIS_COMPUTE_TYPED_BUFFER");
            if k.typed_grid {
                view.push_str(", .typed_grid = true");
            }
        }
        if !k.indexed.is_empty() {
            view.push_str(", .root_kind = RL_ORBIS_COMPUTE_INDEXED_USER_BUFFER, .indexed = {");
            for b in &k.indexed {
                write!(
                    view,
                    "{{ .pair = {}, .extent = {}, .write = {}{} }},",
                    b.pair,
                    b.extent,
                    b.write,
                    if b.scalar { ", .scalar = true" } else { "" }
                )?;
            }
            view.push_str(" }");
        }
        if k.anchor_bytes != 0 {
            write!(view, ", .anchor_bytes = {}", k.anchor_bytes)?;
        }
        if key.dx10 {
            view.push_str(", .rsrc1_dx10 = true");
        }
        if let Some(read) = &k.second {
            write!(
                view,
                ", .second_pair = {}, .second_displacement = {}, .second_bytes = {}",
                read.pair + 1,
                read.offset,
                read.bytes
            )?;
        }
        for (name, descriptor) in [("image_read", k.image_read), ("image_store", k.image_store)] {
            if let Some(d) = descriptor {
                write!(
                    view,
                    ", .{name} = {{ .pair = {}, .offset = {}, .load_words = {}, .first_word = {} }}",
                    d.user_pair, d.load_offset, d.load_words, d.first_word
                )?;
            }
        }
        if k.image_store_1d {
            view.push_str(", .image_store_1d = true");
        }
        writeln!(
            rows,
            "    {{ .code = code{i}, .code_bytes = sizeof code{i}, .spv = spv{i}, .spv_bytes = sizeof spv{i}, .rsrc2 = {:#x}, .rsrc1_mode = {:#x}, .source = {:#x}ull, .pointer_pair = {}, .raw_buffer = {}, .displacement = {}, .bytes = {}, .group_store = {}, .threads = {{ {}, {}, {} }}, .wave64 = {}, .group_stride = {}{recipe}{view} }},",
            key.rsrc2,
            key.mode,
            k.source,
            if k.recipe.is_some() { 0 } else { k.pair + 1 },
            k.raw,
            k.first,
            k.bytes,
            key.group_store,
            key.threads[0],
            key.threads[1],
            key.threads[2],
            key.wave64,
            k.group_stride
        )?;
    }
    writeln!(c, "static const rl_orbis_compute kernels[] = {{\n{rows}}};")?;
    Ok(("kernels", catalog.len()))
}
