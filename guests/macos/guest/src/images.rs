//! Which shared-cache images a program needs lifted: the ones whose code
//! can run. dyld loads a program's whole link closure but leaves most of it
//! uninitialized (\"delayed\"): libSystem links Foundation upward, and on
//! macOS 26.4 a hello world maps 600 images and initializes 45. The images
//! whose code can run are found the way the cache's own links are bound:
//! from the program's libraries, follow every pointer in an image's data
//! (the slide info lists them), every direct branch in its code to a
//! function start of another image (the cache builder turns stubs into
//! branches) and every re-export; then add the plain links of what was
//! reached, one level deep. On macOS 26.4 that finds dyld's 44 eager images
//! for libSystem: the last step brings libobjc's C++ and Rosetta
//! libraries, which nothing visible in the cache points at, plus a few
//! images dyld delays (an extra image costs lift time, a missing one a
//! stop).

use std::collections::{BTreeSet, VecDeque};

use relift_macos_formats::dsc::{Cache, Image};
use relift_objfile::macho::LinkKind;

/// The images of the cache by their `__TEXT` range: start, end, image
/// index.
fn text_ranges(cache: &Cache) -> Result<Vec<(u64, u64, usize)>, String> {
    let mut out = Vec::new();
    for (i, img) in cache.images.iter().enumerate() {
        let m = cache.commands(img.addr)?;
        if let Some(t) = m.segment_commands.iter().find(|s| s.name == "__TEXT") {
            out.push((t.vmaddr, t.vmaddr + t.vmsize, i));
        }
    }
    out.sort_unstable();
    Ok(out)
}

fn owner(ranges: &[(u64, u64, usize)], addr: u64) -> Option<usize> {
    let i = ranges.partition_point(|r| r.0 <= addr).checked_sub(1)?;
    let r = ranges[i];
    (addr < r.1).then_some(r.2)
}

/// The targets of the direct branches in `code` at `addr` that may leave
/// their image: A64 `B` and `BL`, or x86-64 `call rel32` and `jmp rel32`
/// (the cache binds calls between images to direct ones). The x86-64 scan
/// reads every byte as a possible opcode, so a target counts only where it
/// is a function start of the image it lands in.
fn branch_targets(x86: bool, addr: u64, code: &[u8]) -> Vec<u64> {
    let mut out = Vec::new();
    if x86 {
        for k in 0..code.len().saturating_sub(4) {
            if code[k] == 0xe8 || code[k] == 0xe9 {
                let rel = i32::from_le_bytes([code[k + 1], code[k + 2], code[k + 3], code[k + 4]]);
                out.push((addr + k as u64 + 5).wrapping_add(i64::from(rel) as u64));
            }
        }
        return out;
    }
    for (k, w) in code.as_chunks::<4>().0.iter().enumerate() {
        let w = u32::from_le_bytes(*w);
        if w & 0x7c00_0000 == 0x1400_0000 {
            let off = (i64::from(((w & 0x03ff_ffff) << 6) as i32) >> 4) as u64;
            out.push((addr + 4 * k as u64).wrapping_add(off));
        }
    }
    out
}

/// The images reached from a set of roots, and the roots that named no
/// image.
#[derive(Debug, Clone, Default)]
pub struct Reach {
    /// The images in the order found, the resolved roots first.
    pub images: Vec<Image>,
    /// The roots `resolve` found no image for, in the order given.
    pub unresolved: Vec<String>,
}

/// The images reached from the libraries `roots` (install paths), in the
/// order found, the roots first. A root that names no image is skipped;
/// [`reached_with`] reports it.
///
/// # Errors
///
/// An image's load commands or slide info cannot be read.
pub fn reached(cache: &Cache, roots: &[&str]) -> Result<Vec<Image>, String> {
    Ok(reached_with(cache, roots, |p| exact(cache, p))?.images)
}

/// The index of the image whose install path is exactly `path`.
#[must_use]
pub fn exact(cache: &Cache, path: &str) -> Option<usize> {
    cache.images.iter().position(|i| i.path == path)
}

/// Like [`reached`], with `resolve` mapping a root to its image index
/// (the macOS guest looks the install path up exactly; the iOS guest
/// rewrites iOS paths first) and the roots it cannot map reported.
///
/// # Errors
///
/// An image's load commands or slide info cannot be read.
pub fn reached_with(
    cache: &Cache,
    roots: &[&str],
    resolve: impl Fn(&str) -> Option<usize>,
) -> Result<Reach, String> {
    let ranges = text_ranges(cache)?;
    let x86 = cache.arch.starts_with("x86_64");
    let mut starts: std::collections::BTreeMap<usize, BTreeSet<u64>> =
        std::collections::BTreeMap::new();
    let mut is_start = |k: usize, a: u64| -> Result<bool, String> {
        if let std::collections::btree_map::Entry::Vacant(e) = starts.entry(k) {
            let t = cache.tables(cache.images[k].addr)?;
            e.insert(t.function_starts.into_iter().collect());
        }
        Ok(starts.get(&k).is_some_and(|s| s.contains(&a)))
    };
    let index = |path: &str| cache.images.iter().position(|i| i.path == path);
    let mut seen = BTreeSet::new();
    let mut order = Vec::new();
    let mut unresolved = Vec::new();
    let mut queue: VecDeque<usize> = VecDeque::new();
    for r in roots {
        match resolve(r) {
            Some(k) => queue.push_back(k),
            None => unresolved.push((*r).to_string()),
        }
    }
    while let Some(i) = queue.pop_front() {
        if !seen.insert(i) {
            continue;
        }
        order.push(i);
        let m = cache.commands(cache.images[i].addr)?;
        let mut found = BTreeSet::new();
        for d in m.dylibs.iter().filter(|d| d.kind == LinkKind::Reexport) {
            if let Some(k) = index(&d.name) {
                found.insert(k);
            }
        }
        for s in m
            .section_commands
            .iter()
            .filter(|s| s.segment == "__TEXT" && s.name == "__text")
        {
            let code = cache
                .read(s.addr, s.size)
                .ok_or_else(|| format!("{}: __text is not mapped", cache.images[i].path))?;
            for t in branch_targets(x86, s.addr, &code) {
                if let Some(o) = owner(&ranges, t)
                    && o != i
                    && !found.contains(&o)
                    && is_start(o, t)?
                {
                    found.insert(o);
                }
            }
        }
        for s in &m.segment_commands {
            if s.name.starts_with("__DATA") || s.name.starts_with("__AUTH") {
                for r in cache.rebases(s.vmaddr, s.vmaddr + s.vmsize)? {
                    if let Some(o) = owner(&ranges, r.target & ((1 << 56) - 1)) {
                        found.insert(o);
                    }
                }
            }
        }
        if std::env::var_os("RELIFT_MAC_WHY").is_some() {
            for k in found.iter().filter(|k| !seen.contains(k)) {
                eprintln!("{} <- {}", cache.images[*k].path, cache.images[i].path);
            }
        }
        queue.extend(found.into_iter().filter(|k| !seen.contains(k)));
    }
    let reached: Vec<usize> = order.clone();
    for i in reached {
        for d in cache.commands(cache.images[i].addr)?.dylibs {
            if d.kind == LinkKind::Normal
                && let Some(k) = index(&d.name)
                && seen.insert(k)
            {
                order.push(k);
            }
        }
    }
    Ok(Reach {
        images: order.into_iter().map(|i| cache.images[i].clone()).collect(),
        unresolved,
    })
}
