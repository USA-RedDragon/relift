//! Scheme detection from the image size and the static evidence.
//!
//! The hotspot addresses are those of the public bankswitching documents
//! (AtariAge `bankswitch_sizes`, Kevin Horton's mapper notes); every
//! address is the low 13 bits the 6507 puts on the bus.

use crate::cartridge::{Decision, Source};
use crate::error::{Error, Result};
use crate::evidence::Evidence;
use crate::scheme::{Choice, Scheme};

/// The hits a hotspot scheme needs before the evidence counts.
pub const MIN_HITS: u32 = 2;

/// How strongly the bytes point at a scheme.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Score {
    /// Distinct hotspot addresses hit.
    pub distinct: u32,
    /// Total hits.
    pub hits: u32,
    /// What was found.
    pub note: String,
}

fn hot(ev: &Evidence, lo: u16, hi: u16, what: &str) -> Option<Score> {
    let (distinct, hits) = ev.spread(lo..=hi);
    (hits >= MIN_HITS).then(|| Score {
        distinct,
        hits,
        note: format!("{hits} accesses of {distinct} hotspot(s) in ${lo:04X}-${hi:04X} ({what})"),
    })
}

/// The evidence for `scheme` in `ev`, if the bytes show any.
#[must_use]
pub fn score(scheme: Scheme, ev: &Evidence) -> Option<Score> {
    match scheme {
        Scheme::F8 => hot(ev, 0x1FF8, 0x1FF9, "f8"),
        Scheme::F6 => hot(ev, 0x1FF6, 0x1FF9, "f6"),
        Scheme::F4 => hot(ev, 0x1FF4, 0x1FFB, "f4"),
        Scheme::Fa => hot(ev, 0x1FF8, 0x1FFA, "fa"),
        Scheme::E0 => hot(ev, 0x1FE0, 0x1FF7, "e0"),
        Scheme::E7 => hot(ev, 0x1FE0, 0x1FEB, "e7"),
        Scheme::F0 => {
            let (all, _) = ev.spread(0x1FE0..=0x1FEF);
            if all > 0 {
                return None;
            }
            hot(ev, 0x1FF0, 0x1FF0, "f0")
        }
        Scheme::Ef => {
            let s = hot(ev, 0x1FE0, 0x1FEF, "ef")?;
            (s.distinct >= 2).then_some(s)
        }
        Scheme::Ua => {
            let a = ev.access_hits(0x0220..=0x0220);
            let b = ev.access_hits(0x0240..=0x0240);
            let hits = a + b;
            (hits >= MIN_HITS).then(|| Score {
                distinct: u32::from(a > 0) + u32::from(b > 0),
                hits,
                note: format!("{hits} accesses of $0220/$0240 (ua)"),
            })
        }
        Scheme::Mb0840 => {
            let a = ev.access_hits(0x0800..=0x0800);
            let b = ev.access_hits(0x0840..=0x0840);
            let hits = a + b;
            (hits >= MIN_HITS).then(|| Score {
                distinct: u32::from(a > 0) + u32::from(b > 0),
                hits,
                note: format!("{hits} accesses of $0800/$0840 (0840)"),
            })
        }
        Scheme::X07 => {
            let mut distinct = 0;
            let mut hits = 0;
            for (a, n) in &ev.accesses {
                if a & 0x180F == 0x080D {
                    distinct += 1;
                    hits += n;
                }
            }
            (hits >= MIN_HITS).then(|| Score {
                distinct,
                hits,
                note: format!("{hits} accesses of {distinct} address(es) matching $08nD (x07)"),
            })
        }
        Scheme::Sb => {
            let (distinct, hits) = ev.spread(0x0800..=0x0FFF);
            (hits >= MIN_HITS).then(|| Score {
                distinct,
                hits,
                note: format!("{hits} accesses in $0800-$0FFF (superbanking)"),
            })
        }
        Scheme::ThreeF => (ev.store_3f > 0).then(|| Score {
            distinct: 1,
            hits: ev.store_3f,
            note: format!("{} stores to $3F (3f)", ev.store_3f),
        }),
        Scheme::ThreeE => (ev.store_3e > 0).then(|| Score {
            distinct: 2,
            hits: ev.store_3e + ev.store_3f,
            note: format!(
                "{} stores to $3E and {} to $3F (3e)",
                ev.store_3e, ev.store_3f
            ),
        }),
        Scheme::Fe => {
            let d = ev.jump_nibbles[0xD];
            let f = ev.jump_nibbles[0xF];
            (d > 0 && f > 0).then(|| Score {
                distinct: 2,
                hits: d + f,
                note: format!("{d} jumps into $Dxxx and {f} into $Fxxx (fe)"),
            })
        }
        Scheme::Cv => {
            let w = ev.write_hits(0x1000..=0x13FF);
            (w >= MIN_HITS).then(|| Score {
                distinct: 1,
                hits: w,
                note: format!("{w} writes to $1000-$13FF (cv RAM)"),
            })
        }
        Scheme::Dpc => {
            let (distinct, hits) = ev.spread(0x1000..=0x107F);
            (hits >= MIN_HITS).then(|| Score {
                distinct,
                hits,
                note: format!("{hits} accesses of $1000-$107F (dpc registers)"),
            })
        }
        Scheme::Rom2k | Scheme::Rom4k | Scheme::Ar => None,
    }
}

/// The scheme a size alone suggests.
#[must_use]
pub fn default_for(len: usize) -> Scheme {
    match len {
        2048 => Scheme::Rom2k,
        4096 => Scheme::Rom4k,
        8192 => Scheme::F8,
        10240 | 10495 => Scheme::Dpc,
        12288 => Scheme::Fa,
        16384 => Scheme::F6,
        32768 => Scheme::F4,
        65536 => Scheme::Ef,
        131_072 | 262_144 => Scheme::Sb,
        n if Scheme::Ar.accepts_size(n) => Scheme::Ar,
        _ => Scheme::ThreeF,
    }
}

/// Whether the bytes show a Superchip: a write to the `$1000-$107F` write
/// port (`$1080-$10FF` reads it back).
#[must_use]
pub fn superchip(ev: &Evidence) -> Option<String> {
    let w = ev.write_hits(0x1000..=0x107F);
    (w >= 1).then(|| format!("{w} writes to $1000-$107F, the Superchip write port"))
}

fn padded(rom: &[u8]) -> bool {
    rom.chunks(4096)
        .all(|b| b.len() >= 256 && b[..256].iter().all(|&x| x == b[0]))
}

/// Decide the scheme of `rom`, or apply `choice`.
///
/// # Errors
///
/// No scheme takes the size, or the choice does not.
pub fn decide(rom: &[u8], ev: &Evidence, choice: Option<Choice>) -> Result<Decision> {
    let len = rom.len();
    if let Some(c) = choice {
        if !c.scheme.accepts_size(len) {
            return Err(Error::SizeMismatch {
                scheme: c.scheme,
                len,
            });
        }
        let mut reasons = vec![format!("scheme {} given explicitly", c.scheme.name())];
        let sc = finish_superchip(c.scheme, c.superchip, ev, rom, &mut reasons);
        return Ok(build(
            c.scheme,
            sc,
            len,
            Source::Override,
            false,
            reasons,
            Vec::new(),
        ));
    }
    let candidates: Vec<Scheme> = Scheme::ALL
        .iter()
        .copied()
        .filter(|s| s.accepts_size(len))
        .collect();
    if candidates.is_empty() {
        return Err(Error::UnknownSize(len));
    }
    let mut present: Vec<(Scheme, Score)> = candidates
        .iter()
        .filter_map(|&s| score(s, ev).map(|sc| (s, sc)))
        .collect();
    if present.iter().any(|(s, _)| *s == Scheme::ThreeE) {
        present.retain(|(s, _)| *s != Scheme::ThreeF);
    }
    present.sort_by_key(|a| std::cmp::Reverse((a.1.distinct, a.1.hits, a.0)));
    let mut reasons = Vec::new();
    let mut ambiguous = false;
    let scheme;
    let mut alternatives = Vec::new();
    if let Some((s, sc)) = present.first() {
        scheme = *s;
        reasons.push(sc.note.clone());
        for (o, osc) in &present[1..] {
            ambiguous = true;
            alternatives.push(*o);
            reasons.push(format!("also fits {}: {}", o.name(), osc.note));
        }
    } else {
        scheme = default_for(len);
        reasons.push(format!(
            "no hotspot evidence; {len} bytes suggests {}",
            scheme.name()
        ));
        if matches!(len, 8192 | 16384 | 65536) {
            ambiguous = true;
            alternatives = candidates
                .iter()
                .copied()
                .filter(|&s| s != scheme && !matches!(s, Scheme::ThreeF | Scheme::ThreeE))
                .collect();
            reasons.push(format!(
                "several schemes take {len} bytes: {}",
                alternatives
                    .iter()
                    .map(|s| s.name())
                    .collect::<Vec<_>>()
                    .join(", ")
            ));
        }
    }
    let sc = finish_superchip(scheme, None, ev, rom, &mut reasons);
    Ok(build(
        scheme,
        sc,
        len,
        Source::Detected,
        ambiguous,
        reasons,
        alternatives,
    ))
}

fn finish_superchip(
    scheme: Scheme,
    asked: Option<bool>,
    ev: &Evidence,
    rom: &[u8],
    reasons: &mut Vec<String>,
) -> bool {
    if !scheme.takes_superchip() {
        return false;
    }
    if let Some(b) = asked {
        return b;
    }
    match superchip(ev) {
        Some(why) => {
            reasons.push(why);
            if padded(rom) {
                reasons.push("the first 256 bytes of every bank are one repeated byte".into());
            }
            true
        }
        None => false,
    }
}

fn build(
    scheme: Scheme,
    superchip: bool,
    len: usize,
    source: Source,
    ambiguous: bool,
    reasons: Vec<String>,
    alternatives: Vec<Scheme>,
) -> Decision {
    Decision {
        scheme,
        superchip,
        banks: scheme.banks(len),
        ram_bytes: scheme.ram_bytes(superchip),
        source,
        ambiguous,
        reasons,
        alternatives,
    }
}
