//! Validate edges between existing discovery starts. Gaps never contribute code.

use super::{Boundary, Plan, Site};
use std::collections::{BTreeMap, BTreeSet};

/// Each pair is a proven instruction address and its owning function entry.
/// No byte outside one of these instructions is copied into executable memory.
pub fn outlined(
    entry: u64,
    text: &[u8],
    starts: impl IntoIterator<Item = (u64, u64)>,
    import: impl Fn(u64) -> Option<Boundary>,
) -> Result<Plan, String> {
    outlined_data(entry, text, starts, import, |_, _, _| false)
}

/// As [`outlined`], allowing fixed memory ranges vouched for by the guest.
/// The last argument of `plain` is true for a store. No tracked, aliased,
/// executable or device-backed range may be admitted.
pub fn outlined_data(
    entry: u64,
    text: &[u8],
    starts: impl IntoIterator<Item = (u64, u64)>,
    import: impl Fn(u64) -> Option<Boundary>,
    plain: impl Fn(u64, u64, bool) -> bool,
) -> Result<Plan, String> {
    outlined_leaves(entry, text, starts, import, plain, &BTreeSet::new())
}

/// A straight-line register leaf with one plain return and no stack writes.
pub fn register_leaf(text: &[u8], entry: u64, starts: impl Iterator<Item = u64>) -> bool {
    let mut offset = 0;
    for pc in starts {
        if entry.checked_add(offset as u64) != Some(pc) {
            return false;
        }
        offset += match &text[offset..] {
            [0xc3] => return true,
            [0x8d, m, sib, ..] if m & 0xc7 == 4 && *m != 0x24 && sib & 7 != 5 => 3,
            [0x89 | 0x01 | 0x29 | 0x39, reg @ 0xc0..=0xff, ..] if reg & 7 != 4 => 2,
            [0xb8..=0xbb | 0xbd..=0xbf, _, _, _, _, ..] => 5,
            _ => return false,
        };
    }
    false
}

/// With a nonempty leaf set, admit only a straight-line caller of those proven functions.
pub fn outlined_leaves(
    entry: u64,
    text: &[u8],
    starts: impl IntoIterator<Item = (u64, u64)>,
    import: impl Fn(u64) -> Option<Boundary>,
    plain: impl Fn(u64, u64, bool) -> bool,
    leaves: &BTreeSet<u64>,
) -> Result<Plan, String> {
    let mut owners = BTreeMap::new();
    let stop = |pc| format!("native-x64-unproved-edge: {pc:#x}");
    for (pc, owner) in starts {
        if owners.insert(pc, owner).is_some() {
            return Err(stop(pc));
        }
    }
    let mut code = Vec::new();
    let mut sites = Vec::new();
    let mut ends = BTreeSet::new();
    let mut accepted = BTreeMap::new();
    let mut edges = vec![(entry, entry)];
    for (pc, owner) in owners {
        if ends.contains(&owner) {
            continue;
        }
        let fail = || stop(pc);
        let off = usize::try_from(pc.checked_sub(entry).ok_or_else(fail)?).map_err(|_| fail())?;
        if off < code.len() {
            return Err(fail());
        }
        let relative = |n, d: i64| {
            pc.checked_add(n)
                .and_then(|v| v.checked_add_signed(d))
                .ok_or_else(fail)
        };
        let disp = |a, b, c, d| i64::from(i32::from_le_bytes([a, b, c, d]));
        let mut next = true;
        let mut trap = None;
        let size = match text.get(off..).ok_or_else(fail)? {
            [0x90, ..] => 1,
            [
                0x64,
                rex @ (0x48 | 0x4c),
                0x8b,
                rm,
                0x25,
                disp @ (0 | 8),
                0,
                0,
                0,
                ..,
            ] if rm & 0xc7 == 4 && !(*rex == 0x48 && *rm == 0x24) => {
                let dst = ((rm >> 3) & 7) | ((rex & 4) << 1);
                trap = Some((1 << 63) | (u64::from(dst) << 32) | u64::from(*disp));
                9
            }
            [0x66, 0x0f, 0x6e | 0xd4 | 0xef | 0xfe, 0xc0..=0xff, ..] => 4,
            [0x66, 0x0f, 0x7e, reg @ 0xc0..=0xff, ..] if reg & 7 != 4 => 4,
            [0xc6, 5, a, b, c, d, _, ..] if plain(relative(7, disp(*a, *b, *c, *d))?, 1, true) => 7,
            [op @ (0x8b | 0x89), reg, a, b, c, d, ..]
                if reg & 0xc7 == 5
                    && *reg != 0x25
                    && plain(relative(6, disp(*a, *b, *c, *d))?, 4, *op == 0x89) =>
            {
                6
            }
            [0xb8..=0xbb | 0xbd..=0xbf, _, _, _, _, ..] => 5,
            [0x48, 0x8d, reg, _, _, _, _, ..] if reg & 0xc7 == 5 && *reg != 0x25 => 7,
            [0x48, 0x8b, reg, 0x24, ..] if reg & 0xc7 == 4 && *reg != 0x24 => 4,
            [0xff, reg @ 0xc0..=0xcf, ..] if reg & 7 != 4 => 2,
            [0x83, reg @ 0xc0..=0xff, _, ..]
                if reg & 7 != 4 && matches!(reg >> 3 & 7, 0 | 5 | 7) =>
            {
                3
            }
            [0x01 | 0x29 | 0x39 | 0x89, reg @ 0xc0..=0xff, ..] if reg & 7 != 4 => 2,
            [0x70..=0x7f | 0xeb | 0xe9 | 0x0f, ..] if !leaves.is_empty() => return Err(fail()),
            [op @ (0x70..=0x7f | 0xeb), d, ..] => {
                edges.push((relative(2, i64::from(*d as i8))?, owner));
                next = *op != 0xeb;
                2
            }
            [0x0f, 0x80..=0x8f, a, b, c, d, ..] => {
                edges.push((relative(6, disp(*a, *b, *c, *d))?, owner));
                6
            }
            [op @ (0xe8 | 0xe9), a, b, c, d, ..] => {
                let to = relative(5, disp(*a, *b, *c, *d))?;
                next = *op == 0xe8;
                if leaves.is_empty() {
                    edges.push((to, if next { to } else { owner }));
                } else if next && to != entry && to >> 62 == 0 && leaves.contains(&to) {
                    trap = Some(to | (1 << 62));
                } else {
                    return Err(fail());
                }
                5
            }
            [0xc3, ..] if owner != entry => {
                next = false;
                1
            }
            [0xff, 0x15, a, b, c, d, ..] => {
                let slot = relative(6, disp(*a, *b, *c, *d))?;
                if slot == 0 || slot >> 62 != 0 {
                    return Err(fail());
                }
                if import(slot).ok_or_else(fail)? == Boundary::Exit {
                    ends.insert(owner);
                    next = false;
                }
                trap = Some(slot);
                6
            }
            _ => return Err(fail()),
        };
        if next {
            edges.push((pc.checked_add(size as u64).ok_or_else(fail)?, owner));
        }
        accepted.insert(pc, owner);
        code.resize(off, 0xcc);
        if let Some(arg) = trap {
            sites.push(Site {
                pc: off,
                next: off + size,
                arg,
            });
            code.extend_from_slice(&[15, 11]);
            code.resize(off + size, 0xcc);
        } else {
            code.extend_from_slice(&text[off..off + size]);
        }
    }
    for (pc, owner) in edges {
        if accepted.get(&pc) != Some(&owner) {
            return Err(stop(pc));
        }
    }
    if sites
        .last()
        .filter(|s| s.fs_read().is_none())
        .and_then(|s| import(s.arg))
        != Some(Boundary::Exit)
    {
        return Err(stop(entry));
    }
    Ok(Plan {
        entry,
        code,
        sites,
        stack_slot: false,
    })
}
