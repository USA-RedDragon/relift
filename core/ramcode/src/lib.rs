//! RAM code versions, CPU-neutral.
//!
//! Code found in writable memory is lifted per version: a run of
//! instructions with the bytes they were found with, keyed by where the CPU
//! fetched the first one ([`Place`]: a guest-defined source, a CPU mode or
//! context, the offset in the source) and a content hash of the bytes that
//! must match. Which bytes must match is the CPU's rule ([`MatchMask`]): a
//! lifter that reads plain operands from memory when the code runs needs
//! only the opcodes and the operands of control transfers to match, so a
//! loop that patches its own operand is one version. Several versions may
//! sit at one place; the runtime (`runtime/core/ramcode.c`,
//! `relift/ramcode.h`) picks the one whose matched bytes equal memory when
//! code is entered there, revalidated by generation counters per source
//! page that the guest's write path bumps.
//!
//! No CPU type appears here: addresses are `u64`, and the context field
//! leaves room for a CPU mode (ARM or Thumb, 65C816 register widths) beside
//! the source and offset.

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

/// Which bytes of one instruction must match for its lifted code to stay
/// valid: the CPU's rule.
pub trait MatchMask {
    /// The mask of `bytes`, one instruction at CPU address `addr` decoded
    /// in CPU mode `ctx` (instruction lengths and immediates may depend on
    /// it): `true` for each byte that must match.
    fn mask(&self, ctx: u16, addr: u64, bytes: &[u8]) -> Vec<bool>;
}

/// Every byte must match (code lifted with constant operands).
#[derive(Clone, Copy, Debug, Default)]
pub struct AllBytes;

impl MatchMask for AllBytes {
    fn mask(&self, _ctx: u16, _addr: u64, bytes: &[u8]) -> Vec<bool> {
        vec![true; bytes.len()]
    }
}

/// One instruction of a version.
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

/// A run of instructions found together in writable memory.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Version {
    /// Where its first byte is fetched from.
    pub at: Place,
    /// The CPU address of its first byte.
    pub addr: u64,
    /// Its instructions, in address order, each right after the one before.
    pub insns: Vec<Insn>,
    /// FNV-1a 64 of the matched bytes in order ([`hash`]).
    pub hash: u64,
}

impl Version {
    /// The bytes it spans.
    #[must_use]
    pub fn len(&self) -> u64 {
        self.insns.iter().map(|i| i.bytes.len() as u64).sum()
    }

    /// Whether it holds no instruction.
    #[must_use]
    pub fn is_empty(&self) -> bool {
        self.insns.is_empty()
    }

    /// Whether it holds an instruction that starts at `p`.
    #[must_use]
    pub fn starts_insn(&self, p: Place) -> bool {
        if p.src != self.at.src || p.ctx != self.at.ctx || p.off < self.at.off {
            return false;
        }
        let mut off = self.at.off;
        for i in &self.insns {
            if off == p.off {
                return true;
            }
            off += i.bytes.len() as u64;
        }
        false
    }

    /// The source pages it spans.
    #[must_use]
    pub fn pages(&self) -> BTreeSet<(u16, u64)> {
        let first = self.at.off >> 8;
        let last = (self.at.off + self.len().max(1) - 1) >> 8;
        (first..=last).map(|p| (self.at.src, p)).collect()
    }
}

/// FNV-1a 64 over the matched bytes of `insns`, in order.
#[must_use]
pub fn hash(insns: &[Insn]) -> u64 {
    let mut h: u64 = 0xcbf2_9ce4_8422_2325;
    for i in insns {
        for (b, m) in i.bytes.iter().zip(&i.mask) {
            if *m {
                h ^= u64::from(*b);
                h = h.wrapping_mul(0x0100_0000_01b3);
            }
        }
    }
    h
}

/// Candidate contents of writable memory the static walk tries, each a
/// source of versions when discovery reaches its bytes as code (files a
/// user's lifted BIOS loads from a disk).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct RamImage {
    /// The source and offset of its first byte.
    pub src: u16,
    /// The offset.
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

/// The versions of a build.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Versions {
    /// By first place and hash.
    pub by_key: BTreeMap<(Place, u64), Version>,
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
        let mut out = Versions::default();
        for (p, v) in &forms {
            let start = v.len() > 1 || !ends.contains(p);
            if !start {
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
                let h = hash(&insns);
                out.by_key.insert(
                    (*p, h),
                    Version {
                        at: *p,
                        addr: first.addr,
                        insns,
                        hash: h,
                    },
                );
            }
        }
        out
    }

    /// The versions that hold an instruction starting at `p`.
    pub fn at(&self, p: Place) -> impl Iterator<Item = &Version> {
        self.by_key.values().filter(move |v| v.starts_insn(p))
    }

    /// The source pages any version spans (the pages whose stores the
    /// guest's write path must report).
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

fn c_bytes(b: &[u8]) -> String {
    let v: Vec<String> = b.iter().map(|x| format!("{x:#04x}")).collect();
    v.join(", ")
}

/// The C name of version `v` (`<prefix>_<src>_<ctx>_<off>_<hash>`).
#[must_use]
pub fn version_name(prefix: &str, v: &Version) -> String {
    format!(
        "{prefix}_{}_{}_{:x}_{:016x}",
        v.at.src, v.at.ctx, v.at.off, v.hash
    )
}

/// The C tables of `v` for `relift/ramcode.h`: one `rl_rc_version` per
/// version, sorted by place and hash, in `static const rl_rc_table
/// <table>`; `unit` names each version's `rl_unit` symbol (declared
/// `extern`).
#[must_use]
pub fn versions_c(v: &Versions, table: &str, unit: &dyn Fn(&Version) -> String) -> String {
    let mut s = String::from("#include <relift/ramcode.h>\n");
    let mut rows = Vec::new();
    for (k, ver) in v.by_key.values().enumerate() {
        let sym = unit(ver);
        let _ = writeln!(s, "extern const rl_unit {sym};");
        let mut insns = Vec::new();
        for (j, i) in ver.insns.iter().enumerate() {
            let mask: Vec<u8> = i.mask.iter().map(|m| u8::from(*m)).collect();
            let _ = writeln!(
                s,
                "static const uint8_t rc{k}_{j}_b[] = {{ {} }};\nstatic const uint8_t rc{k}_{j}_m[] = {{ {} }};",
                c_bytes(&i.bytes),
                c_bytes(&mask)
            );
            insns.push(format!(
                "{{ UINT64_C({:#x}), {}u, rc{k}_{j}_b, rc{k}_{j}_m }}",
                i.addr,
                i.bytes.len()
            ));
        }
        let _ = writeln!(
            s,
            "static const rl_rc_insn rc{k}[] = {{ {} }};",
            insns.join(", ")
        );
        rows.push(format!(
            "    {{ {}u, {}u, UINT64_C({:#x}), UINT64_C({:#x}), UINT64_C({:#018x}), rc{k}, {}u, &{sym} }},",
            ver.at.src,
            ver.at.ctx,
            ver.at.off,
            ver.addr,
            ver.hash,
            ver.insns.len()
        ));
    }
    let _ = writeln!(s, "static const rl_rc_version {table}_v[] = {{");
    if rows.is_empty() {
        s.push_str("    { 0u, 0u, 0u, 0u, 0u, NULL, 0u, NULL },\n");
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

    fn found(src: u16, off: u64, bytes: &[u8]) -> Found {
        Found {
            at: Place { src, ctx: 0, off },
            addr: off,
            bytes: bytes.to_vec(),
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
        let p = Place {
            src: 0,
            ctx: 0,
            off: 0x300,
        };
        assert_eq!(v.at(p).count(), 2);
        let lens: BTreeSet<usize> = v.by_key.values().map(|x| x.insns.len()).collect();
        assert_eq!(lens, BTreeSet::from([1, 2]));
    }

    #[test]
    fn a_patched_operand_is_one_version_under_a_live_rule_and_two_under_all_bytes() {
        let f = [
            found(0, 0x300, &[0xAD, 0x00, 0x20]),
            found(0, 0x300, &[0xAD, 0x01, 0x20]),
            found(0, 0x303, &[0x60]),
        ];
        assert_eq!(Versions::build(&f, &Opcode).by_key.len(), 1);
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
    fn the_c_table_lists_each_version_with_its_masks() {
        let v = Versions::build(&[found(0, 0x300, &[0xAD, 0x00, 0x20])], &Opcode);
        let c = versions_c(&v, "rc_table", &|ver| version_name("rl_unit_rc", ver));
        assert!(
            c.contains("static const uint8_t rc0_0_m[] = { 0x01, 0x00, 0x00 };"),
            "{c}"
        );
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
