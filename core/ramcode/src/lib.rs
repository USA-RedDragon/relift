//! RAM code versions, CPU-neutral.
//!
//! Code found in writable memory is lifted per version: a run of bytes (an
//! instruction sequence, a function, a whole loaded program) with the bytes
//! it was found with, keyed by where the CPU fetched its first byte
//! ([`Place`]: a guest-defined source, a CPU mode, the offset in the source)
//! and a content hash of the bytes that must match. Which bytes must match
//! is the CPU's rule ([`MatchMask`]): a lifter that reads plain operands
//! from memory when the code runs needs only opcodes and the operands of
//! control transfers to match, so a loop that patches its own operand is
//! one version. A version's bytes live in a blob of the build (one per
//! table, or a [`RamImage`] the program was loaded from), so tables grow
//! with the program, not per instruction; the bytes that need not match
//! are listed as skipped ranges.
//!
//! The runtime (`runtime/core/ramcode.c`, `relift/ramcode.h`) picks the
//! version whose matched bytes equal memory when code is entered there,
//! revalidated by generation counters per source page that every writer of
//! that memory bumps; one counter set per memory is shared by every CPU
//! that runs from it, each CPU with its own table.
//!
//! No CPU type appears here: addresses are `u64`, the context field holds
//! a CPU mode (ARM or Thumb, 65C816 register widths), and
//! [`MatchMask::block`] maps an address and mode to the CPU's u64 block
//! address, the key its lifted units (and relift-discover) use.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;

/// Where code is fetched from.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct Place {
    /// The guest's source id (a RAM bank, an aux RAM, a cartridge RAM).
    pub src: u16,
    /// The CPU mode the code was decoded in (0 for a CPU with one). It is
    /// CPU state, not memory's: one RAM may hold versions under several
    /// modes.
    pub ctx: u16,
    /// The offset in the source.
    pub off: u64,
}

impl Place {
    /// The place `n` bytes further on in the same source and mode.
    #[must_use]
    pub fn plus(self, n: u64) -> Place {
        Place {
            off: self.off + n,
            ..self
        }
    }

    /// The source page (256 bytes) the place is in.
    #[must_use]
    pub fn page(self) -> (u16, u64) {
        (self.src, self.off >> 8)
    }
}

/// The CPU's rules for RAM code.
pub trait MatchMask {
    /// The mask of `bytes`, one instruction at CPU address `addr` decoded
    /// in CPU mode `ctx` (instruction lengths and immediates may depend on
    /// it): `true` for each byte that must match.
    fn mask(&self, ctx: u16, addr: u64, bytes: &[u8]) -> Vec<bool>;

    /// The block address of CPU address `addr` in mode `ctx`: the key the
    /// CPU's lifted units and discovery use (a mode bit above the address
    /// range, as relift-discover's block addresses have it). It must keep
    /// offsets within a version: `block(addr + n, ctx) == block(addr, ctx) +
    /// n`. By default the mode sits in bits 48 to 63.
    fn block(&self, addr: u64, ctx: u16) -> u64 {
        addr | (u64::from(ctx) << 48)
    }
}

/// Every byte must match (code lifted with constant operands).
#[derive(Clone, Copy, Debug, Default)]
pub struct AllBytes;

impl MatchMask for AllBytes {
    fn mask(&self, _ctx: u16, _addr: u64, bytes: &[u8]) -> Vec<bool> {
        vec![true; bytes.len()]
    }
}

/// One instruction of a version built from instructions found one by one.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Insn {
    /// The CPU address.
    pub addr: u64,
    /// Its bytes as found.
    pub bytes: Vec<u8>,
    /// The bytes that must match.
    pub mask: Vec<bool>,
}

impl Insn {
    /// The bytes with those that need not match zeroed.
    #[must_use]
    pub fn matched(&self) -> Vec<u8> {
        self.bytes
            .iter()
            .zip(&self.mask)
            .map(|(b, m)| if *m { *b } else { 0 })
            .collect()
    }
}

/// A version: a run of bytes in writable memory and the bytes it was found
/// with.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Version {
    /// Where its first byte is fetched from.
    pub at: Place,
    /// The CPU address of its first byte.
    pub addr: u64,
    /// The block address of its first byte ([`MatchMask::block`]).
    pub block: u64,
    /// The bytes it spans.
    pub len: u64,
    /// The blob its bytes are in ([`Versions::blobs`]) and the offset there.
    pub blob: usize,
    /// The offset of its first byte in the blob.
    pub blob_off: u64,
    /// The ranges of bytes that need not match, relative to its first byte,
    /// sorted and disjoint: (offset, length).
    pub skips: Vec<(u64, u64)>,
    /// Its instructions, when it was built from instructions found one by
    /// one; empty for a version cut from a [`RamImage`].
    pub insns: Vec<Insn>,
    /// FNV-1a 64 of the bytes that must match, in order.
    pub hash: u64,
}

impl Version {
    /// Whether `p` falls inside it.
    #[must_use]
    pub fn holds(&self, p: Place) -> bool {
        p.src == self.at.src
            && p.ctx == self.at.ctx
            && p.off >= self.at.off
            && p.off < self.at.off + self.len.max(1)
    }

    /// The source pages it spans.
    #[must_use]
    pub fn pages(&self) -> BTreeSet<(u16, u64)> {
        let first = self.at.off >> 8;
        let last = (self.at.off + self.len.max(1) - 1) >> 8;
        (first..=last).map(|p| (self.at.src, p)).collect()
    }
}

/// FNV-1a 64 of `bytes` outside `skips` (sorted, disjoint, relative).
#[must_use]
pub fn hash_skipping(bytes: &[u8], skips: &[(u64, u64)]) -> u64 {
    let mut h: u64 = 0xcbf2_9ce4_8422_2325;
    let mut s = skips.iter().peekable();
    for (i, b) in bytes.iter().enumerate() {
        let i = i as u64;
        while s.peek().is_some_and(|(o, l)| o + l <= i) {
            s.next();
        }
        if s.peek().is_some_and(|(o, _)| *o <= i) {
            continue;
        }
        h ^= u64::from(*b);
        h = h.wrapping_mul(0x0100_0000_01b3);
    }
    h
}

/// The skipped ranges of a mask: runs of `false`.
#[must_use]
pub fn skips_of(mask: &[bool]) -> Vec<(u64, u64)> {
    let mut out: Vec<(u64, u64)> = Vec::new();
    for (i, m) in mask.iter().enumerate() {
        if *m {
            continue;
        }
        let i = i as u64;
        match out.last_mut() {
            Some((o, l)) if *o + *l == i => *l += 1,
            _ => out.push((i, 1)),
        }
    }
    out
}

/// Candidate contents of writable memory: a program image loaded before it
/// runs (a disc's executable, files a user's lifted BIOS loads), from which
/// versions are cut by offset and length without copying.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct RamImage {
    /// The source it is loaded into.
    pub src: u16,
    /// The offset in the source of its first byte.
    pub off: u64,
    /// The bytes.
    pub bytes: Vec<u8>,
    /// What it is, for reports.
    pub label: String,
}

/// One instruction found in writable memory: where, at which CPU address,
/// with which bytes.
#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct Found {
    /// Where it is fetched from.
    pub at: Place,
    /// Its CPU address.
    pub addr: u64,
    /// Its bytes.
    pub bytes: Vec<u8>,
}

/// A run of a [`RamImage`] that is one version: a function or any run of
/// code discovery found there.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Run {
    /// The CPU mode.
    pub ctx: u16,
    /// The CPU address of its first byte.
    pub addr: u64,
    /// Its offset in the image.
    pub off: u64,
    /// Its length.
    pub len: u64,
    /// Ranges that need not match, relative to its first byte.
    pub skips: Vec<(u64, u64)>,
}

/// The versions of one CPU's build, and the blobs their bytes are in.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Versions {
    /// By first place and hash.
    pub by_key: BTreeMap<(Place, u64), Version>,
    /// The bytes of the versions: blob 0 holds those built from found
    /// instructions, the others are the images versions were cut from.
    pub blobs: Vec<Vec<u8>>,
}

impl Versions {
    /// Groups the instructions `found` into versions under the CPU's rule.
    ///
    /// The forms at one place are told apart by their matched bytes; forms
    /// that differ only in bytes that need not match are one form. A
    /// version starts at each form of a place that has several, and at
    /// each place no instruction found falls through to; it goes on through
    /// the instruction right after it while that place has exactly one
    /// form.
    #[must_use]
    pub fn build(found: &[Found], cpu: &dyn MatchMask) -> Versions {
        let mut forms: BTreeMap<Place, Vec<Insn>> = BTreeMap::new();
        for f in found {
            let insn = Insn {
                addr: f.addr,
                bytes: f.bytes.clone(),
                mask: cpu.mask(f.at.ctx, f.addr, &f.bytes),
            };
            let at = forms.entry(f.at).or_default();
            if !at
                .iter()
                .any(|i| i.bytes.len() == insn.bytes.len() && i.matched() == insn.matched())
            {
                at.push(insn);
            }
        }
        let ends: BTreeSet<Place> = forms
            .iter()
            .flat_map(|(p, v)| v.iter().map(move |i| p.plus(i.bytes.len() as u64)))
            .collect();
        let mut out = Versions {
            by_key: BTreeMap::new(),
            blobs: vec![Vec::new()],
        };
        for (p, v) in &forms {
            if v.len() == 1 && ends.contains(p) {
                continue;
            }
            for first in v {
                let mut insns = vec![first.clone()];
                let mut next = p.plus(first.bytes.len() as u64);
                while let Some(f) = forms.get(&next) {
                    if f.len() != 1 || insns.len() > forms.len() {
                        break;
                    }
                    insns.push(f[0].clone());
                    next = next.plus(f[0].bytes.len() as u64);
                }
                let bytes: Vec<u8> = insns.iter().flat_map(|i| i.bytes.clone()).collect();
                let mask: Vec<bool> = insns.iter().flat_map(|i| i.mask.clone()).collect();
                let skips = skips_of(&mask);
                let h = hash_skipping(&bytes, &skips);
                if out.by_key.contains_key(&(*p, h)) {
                    continue;
                }
                let blob_off = out.blobs[0].len() as u64;
                out.blobs[0].extend_from_slice(&bytes);
                out.by_key.insert(
                    (*p, h),
                    Version {
                        at: *p,
                        addr: first.addr,
                        block: cpu.block(first.addr, p.ctx),
                        len: bytes.len() as u64,
                        blob: 0,
                        blob_off,
                        skips,
                        insns,
                        hash: h,
                    },
                );
            }
        }
        out
    }

    /// Adds the runs of `image` as versions whose bytes stay in the image
    /// (no copy per version); returns the image's blob index.
    pub fn add_image(&mut self, image: &RamImage, runs: &[Run], cpu: &dyn MatchMask) -> usize {
        if self.blobs.is_empty() {
            self.blobs.push(Vec::new());
        }
        let blob = self.blobs.len();
        self.blobs.push(image.bytes.clone());
        for r in runs {
            let end = (r.off + r.len).min(image.bytes.len() as u64);
            if r.off >= end {
                continue;
            }
            let bytes = &image.bytes[r.off as usize..end as usize];
            let h = hash_skipping(bytes, &r.skips);
            let at = Place {
                src: image.src,
                ctx: r.ctx,
                off: image.off + r.off,
            };
            self.by_key.insert(
                (at, h),
                Version {
                    at,
                    addr: r.addr,
                    block: cpu.block(r.addr, r.ctx),
                    len: end - r.off,
                    blob,
                    blob_off: r.off,
                    skips: r.skips.clone(),
                    insns: Vec::new(),
                    hash: h,
                },
            );
        }
        blob
    }

    /// The versions `p` falls inside.
    pub fn at(&self, p: Place) -> impl Iterator<Item = &Version> {
        self.by_key.values().filter(move |v| v.holds(p))
    }

    /// The source pages any version spans (the pages whose writers must
    /// report their stores).
    #[must_use]
    pub fn watched(&self) -> BTreeSet<(u16, u64)> {
        self.by_key.values().flat_map(Version::pages).collect()
    }
}

/// What the build-time concrete run reports, as it runs.
pub trait Recorder {
    /// An instruction ran from writable memory at `at`, CPU address `addr`.
    fn executed(&mut self, at: Place, addr: u64, bytes: &[u8]);
    /// A store reached writable memory at `at`.
    fn stored(&mut self, at: Place, value: u8);
}

/// A [`Recorder`] that keeps everything.
#[derive(Clone, Debug, Default)]
pub struct Recording {
    /// The instructions run from writable memory, each form once.
    pub executed: BTreeSet<Found>,
    /// The bytes stored at each place.
    pub stores: BTreeMap<Place, BTreeSet<u8>>,
}

impl Recorder for Recording {
    fn executed(&mut self, at: Place, addr: u64, bytes: &[u8]) {
        self.executed.insert(Found {
            at,
            addr,
            bytes: bytes.to_vec(),
        });
    }

    fn stored(&mut self, at: Place, value: u8) {
        self.stores.entry(at).or_default().insert(value);
    }
}

impl Recording {
    /// The versions of what ran.
    #[must_use]
    pub fn versions(&self, cpu: &dyn MatchMask) -> Versions {
        let found: Vec<Found> = self.executed.iter().cloned().collect();
        Versions::build(&found, cpu)
    }
}

/// The C name of version `v` (`<prefix>_<src>_<ctx>_<off>_<hash>`).
#[must_use]
pub fn version_name(prefix: &str, v: &Version) -> String {
    format!(
        "{prefix}_{}_{}_{:x}_{:016x}",
        v.at.src, v.at.ctx, v.at.off, v.hash
    )
}

fn c_blob(s: &mut String, name: &str, b: &[u8]) {
    let _ = write!(s, "static const uint8_t {name}[{}] = {{", b.len().max(1));
    if b.is_empty() {
        s.push('0');
    }
    for (i, x) in b.iter().enumerate() {
        if i % 24 == 0 {
            s.push_str("\n    ");
        }
        let _ = write!(s, "{x},");
    }
    s.push_str("\n};\n");
}

/// The C tables of `v` for `relift/ramcode.h`: the blobs once each, then
/// one `rl_rc_version` per version (sorted by place and hash) pointing into
/// its blob with its skipped ranges, in `static const rl_rc_table
/// <table>`; `unit` names each version's `rl_unit` symbol (declared
/// `extern`). The size is linear in the blobs and the skipped ranges, never
/// per instruction.
#[must_use]
pub fn versions_c(v: &Versions, table: &str, unit: &dyn Fn(&Version) -> String) -> String {
    let mut s = String::from("#include <relift/ramcode.h>\n");
    for (i, b) in v.blobs.iter().enumerate() {
        c_blob(&mut s, &format!("{table}_blob{i}"), b);
    }
    let mut rows = Vec::new();
    for (k, ver) in v.by_key.values().enumerate() {
        let sym = unit(ver);
        let _ = writeln!(s, "extern const rl_unit {sym};");
        let skips = if ver.skips.is_empty() {
            "NULL".to_string()
        } else {
            let items: Vec<String> = ver
                .skips
                .iter()
                .map(|(o, l)| format!("{{ {o}u, {l}u }}"))
                .collect();
            let _ = writeln!(
                s,
                "static const rl_rc_skip {table}_s{k}[] = {{ {} }};",
                items.join(", ")
            );
            format!("{table}_s{k}")
        };
        rows.push(format!(
            "    {{ {}u, {}u, UINT64_C({:#x}), UINT64_C({:#x}), UINT64_C({:#x}), UINT64_C({:#x}), UINT64_C({:#018x}), {table}_blob{} + {}, {skips}, {}u, &{sym} }},",
            ver.at.src,
            ver.at.ctx,
            ver.at.off,
            ver.addr,
            ver.block,
            ver.len,
            ver.hash,
            ver.blob,
            ver.blob_off,
            ver.skips.len()
        ));
    }
    let _ = writeln!(s, "static const rl_rc_version {table}_v[] = {{");
    if rows.is_empty() {
        s.push_str("    { 0u, 0u, 0u, 0u, 0u, 0u, 0u, NULL, NULL, 0u, NULL },\n");
    }
    for r in &rows {
        s.push_str(r);
        s.push('\n');
    }
    let _ = writeln!(
        s,
        "}};\nstatic const rl_rc_table {table} = {{ {table}_v, {}u }};",
        rows.len()
    );
    s
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A CPU that reads operands live: only the first byte must match.
    struct Opcode;

    impl MatchMask for Opcode {
        fn mask(&self, _ctx: u16, _addr: u64, bytes: &[u8]) -> Vec<bool> {
            (0..bytes.len()).map(|i| i == 0).collect()
        }
    }

    /// A CPU with two modes whose block addresses put the mode in bit 32.
    struct TwoModes;

    impl MatchMask for TwoModes {
        fn mask(&self, _ctx: u16, _addr: u64, bytes: &[u8]) -> Vec<bool> {
            vec![true; bytes.len()]
        }

        fn block(&self, addr: u64, ctx: u16) -> u64 {
            addr | (u64::from(ctx) << 32)
        }
    }

    fn found(src: u16, off: u64, bytes: &[u8]) -> Found {
        Found {
            at: Place { src, ctx: 0, off },
            addr: off,
            bytes: bytes.to_vec(),
        }
    }

    fn place(off: u64) -> Place {
        Place {
            src: 0,
            ctx: 0,
            off,
        }
    }

    #[test]
    fn two_opcodes_at_one_address_are_two_versions() {
        let v = Versions::build(
            &[
                found(0, 0x300, &[0xAD, 0x00, 0x20]),
                found(0, 0x303, &[0x60]),
                found(0, 0x300, &[0xA9, 0x05]),
            ],
            &Opcode,
        );
        assert_eq!(v.by_key.len(), 2, "{v:?}");
        assert_eq!(v.at(place(0x300)).count(), 2);
        let lens: BTreeSet<u64> = v.by_key.values().map(|x| x.len).collect();
        assert_eq!(lens, BTreeSet::from([2, 4]));
        assert_eq!(v.blobs[0].len(), 6);
    }

    #[test]
    fn a_patched_operand_is_one_version_under_a_live_rule_and_two_under_all_bytes() {
        let f = [
            found(0, 0x300, &[0xAD, 0x00, 0x20]),
            found(0, 0x300, &[0xAD, 0x01, 0x20]),
            found(0, 0x303, &[0x60]),
        ];
        let live = Versions::build(&f, &Opcode);
        assert_eq!(live.by_key.len(), 1);
        let v = live.by_key.values().next().expect("one");
        assert_eq!(v.skips, vec![(1, 2)]);
        assert_eq!(Versions::build(&f, &AllBytes).by_key.len(), 2);
    }

    #[test]
    fn two_sources_at_one_cpu_address_are_kept_apart() {
        let v = Versions::build(&[found(2, 0x0, &[0x60]), found(3, 0x0, &[0x60])], &Opcode);
        assert_eq!(v.by_key.len(), 2);
        let srcs: BTreeSet<u16> = v.by_key.keys().map(|(p, _)| p.src).collect();
        assert_eq!(srcs, BTreeSet::from([2, 3]));
        assert_eq!(v.watched(), BTreeSet::from([(2, 0), (3, 0)]));
    }

    #[test]
    fn block_addresses_carry_the_mode() {
        let mut f = found(0, 0x100, &[0x01, 0x02]);
        f.at.ctx = 1;
        let v = Versions::build(&[f], &TwoModes);
        let ver = v.by_key.values().next().expect("one");
        assert_eq!(ver.block, 0x1_0000_0100);
        assert_eq!(Opcode.block(0x100, 2), 0x0002_0000_0000_0100);
    }

    #[test]
    fn versions_cut_from_an_image_share_its_bytes() {
        let bytes: Vec<u8> = (0..0x10_0000u32)
            .map(|i| (i.wrapping_mul(2_654_435_761) >> 24) as u8)
            .collect();
        let image = RamImage {
            src: 1,
            off: 0x1_0000,
            bytes,
            label: "program".into(),
        };
        let mut v = Versions::default();
        let runs = [
            Run {
                ctx: 0,
                addr: 0x8c01_0000,
                off: 0,
                len: 0x8_0000,
                skips: vec![(4, 4)],
            },
            Run {
                ctx: 0,
                addr: 0x8c09_0000,
                off: 0x8_0000,
                len: 0x8_0000,
                skips: Vec::new(),
            },
        ];
        let blob = v.add_image(&image, &runs, &AllBytes);
        assert_eq!(blob, 1);
        assert_eq!(v.blobs.len(), 2);
        assert_eq!(v.by_key.len(), 2);
        let first = v
            .at(Place {
                src: 1,
                ctx: 0,
                off: 0x1_0010,
            })
            .next()
            .expect("the first run holds it");
        assert_eq!((first.blob, first.blob_off, first.len), (1, 0, 0x8_0000));
        let c = versions_c(&v, "t", &|ver| version_name("u", ver));
        assert!(
            c.contains("t_blob1 + 524288"),
            "a run points into the image"
        );
        assert!(c.contains("static const rl_rc_skip t_s0[] = { { 4u, 4u } };"));
        assert!(c.len() < 6 * 0x10_0000, "linear in the image: {}", c.len());
    }

    #[test]
    fn hashes_skip_what_need_not_match() {
        let a = hash_skipping(&[1, 2, 3, 4], &[(1, 2)]);
        let b = hash_skipping(&[1, 9, 9, 4], &[(1, 2)]);
        assert_eq!(a, b);
        assert_ne!(a, hash_skipping(&[1, 2, 3, 5], &[(1, 2)]));
        assert_eq!(
            skips_of(&[true, false, false, true, false]),
            vec![(1, 2), (4, 1)]
        );
    }

    #[test]
    fn the_c_table_points_each_version_into_its_blob() {
        let v = Versions::build(&[found(0, 0x300, &[0xAD, 0x00, 0x20])], &Opcode);
        let c = versions_c(&v, "rc_table", &|ver| version_name("rl_unit_rc", ver));
        assert!(
            c.contains("static const rl_rc_skip rc_table_s0[] = { { 1u, 2u } };"),
            "{c}"
        );
        assert!(c.contains("rc_table_blob0 + 0, rc_table_s0, 1u,"), "{c}");
        assert!(
            c.contains("static const rl_rc_table rc_table = { rc_table_v, 1u };"),
            "{c}"
        );
        assert!(
            c.contains("extern const rl_unit rl_unit_rc_0_0_300_"),
            "{c}"
        );
    }
}
