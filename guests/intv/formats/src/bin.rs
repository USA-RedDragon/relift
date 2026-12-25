//! BIN images: big-endian 16-bit words with no header, placed by a CFG
//! file or by relift's default map. The placement follows the LUIGI
//! specification's rules for `bin2luigi`: a `[mapping]` segment lives in the
//! cartridge memory at its own CP1610 address, Mattel paged segments are
//! packed at the top of the cartridge memory and listed in the page flipping
//! table, `[preload]` loads the cartridge memory only.

use crate::cfg::Cfg;
use crate::error::{Error, Result};
use crate::map::{
    BANKSW, CART_WORDS, Compat, Features, Layout, NARROW, PFE, READ, Range, Segment, WRITE,
};
use crate::map::{MemKind, Preload};

/// The default map relift uses for a BIN with no CFG: the common 16K-word
/// cartridge layout, `$0000-$1FFF` at `$5000`, `$2000-$2FFF` at `$D000`,
/// `$3000-$3FFF` at `$F000`. Smaller images use the first rows.
pub const DEFAULT_MAP: &[(u32, u32, u16)] = &[
    (0x0000, 0x1FFF, 0x5000),
    (0x2000, 0x2FFF, 0xD000),
    (0x3000, 0x3FFF, 0xF000),
];

/// A BIN image placed in the cartridge memory.
#[derive(Debug, Clone)]
pub struct Placed {
    /// The memory and its tables.
    pub layout: Layout,
    /// The segments, for display.
    pub segments: Vec<Segment>,
    /// The `[preload]` blocks.
    pub preloads: Vec<Preload>,
    /// What the CFG asks for.
    pub features: Features,
    /// Why the map is what it is.
    pub notes: Vec<String>,
}

/// The words of a BIN image.
///
/// # Errors
///
/// The image is empty or not whole words.
pub fn words(bytes: &[u8]) -> Result<Vec<u16>> {
    if bytes.is_empty() {
        return Err(Error::Empty);
    }
    if !bytes.len().is_multiple_of(2) {
        return Err(Error::OddLength(bytes.len()));
    }
    Ok(bytes
        .as_chunks::<2>()
        .0
        .iter()
        .map(|c| u16::from_be_bytes(*c))
        .collect())
}

/// Place a BIN image by its CFG, or by [`DEFAULT_MAP`] without one.
///
/// coverage: intv/formats bin.raw bin.default
///
/// # Errors
///
/// The image is not whole words, a mapping reads past its end, or it is
/// larger than the default map without a CFG.
pub fn place(bytes: &[u8], cfg: Option<&Cfg>) -> Result<Placed> {
    let w = words(bytes)?;
    let mut notes = Vec::new();
    let own;
    let cfg = match cfg {
        Some(c) => c,
        None => {
            if w.len() > 0x4000 {
                return Err(Error::NeedsCfg(w.len()));
            }
            let mut c = Cfg::default();
            for &(lo, hi, addr) in DEFAULT_MAP {
                if (lo as usize) < w.len() {
                    c.mapping.push(crate::cfg::Mapping {
                        lo,
                        hi: hi.min(w.len() as u32 - 1),
                        addr,
                        page: None,
                    });
                }
            }
            notes.push(
                "no CFG: relift's default map ($0000-$1FFF at $5000, $2000-$2FFF at $D000, \
                 $3000-$3FFF at $F000); give the CFG if the program sits elsewhere"
                    .to_string(),
            );
            own = c;
            &own
        }
    };
    let mut layout = Layout::default();
    let mut segments = Vec::new();
    let slice = |lo: u32, hi: u32| -> Result<&[u16]> {
        if hi as usize >= w.len() {
            return Err(Error::MappingPastEnd {
                lo,
                hi,
                words: w.len(),
            });
        }
        Ok(&w[lo as usize..=hi as usize])
    };
    let mut paged: Vec<(u8, u8, Vec<u16>, u16)> = Vec::new();
    for m in &cfg.mapping {
        let data = slice(m.lo, m.hi)?;
        let end = u32::from(m.addr) + (m.hi - m.lo);
        if end > 0xFFFF {
            return Err(Error::Cfg {
                line: 0,
                msg: format!("mapping at ${:04X} runs past $FFFF", m.addr),
            });
        }
        let range = Range {
            lo: m.addr,
            hi: end as u16,
        };
        match m.page {
            None => {
                layout.load(u32::from(m.addr), data);
                layout.grant(range, READ);
                segments.push(Segment {
                    range,
                    page: None,
                    at: u32::from(m.addr),
                });
            }
            Some(pg) => {
                let chap = (m.addr >> 12) as u8;
                let off = m.addr & 0x0FFF;
                match paged.iter_mut().find(|p| p.0 == chap && p.1 == pg) {
                    Some(p) => {
                        let need = usize::from(off) + data.len();
                        if p.2.len() < need {
                            p.2.resize(need, 0);
                        }
                        p.2[usize::from(off)..need].copy_from_slice(data);
                    }
                    None => {
                        let mut v = vec![0u16; usize::from(off)];
                        v.extend_from_slice(data);
                        paged.push((chap, pg, v, off));
                    }
                }
                segments.push(Segment {
                    range,
                    page: Some(pg),
                    at: 0,
                });
            }
        }
    }
    let mut at = CART_WORDS;
    for chap in (0..16u8).rev() {
        let mut has = false;
        for pg in (0..16u8).rev() {
            let Some(p) = paged.iter().find(|p| p.0 == chap && p.1 == pg) else {
                continue;
            };
            at -= 0x1000;
            layout.load(at, &p.2);
            layout.flip[usize::from(chap) << 4 | usize::from(pg)] =
                ((at >> 8) as u16 & 0xFFF0) | u16::from(READ);
            for s in segments
                .iter_mut()
                .filter(|s| s.page == Some(pg) && (s.range.lo >> 12) as u8 == chap)
            {
                s.at = at + u32::from(s.range.lo & 0x0FFF);
            }
            has = true;
        }
        if has {
            let base = usize::from(chap) << 4;
            for f in &mut layout.flip[base..base + 16] {
                *f |= PFE;
            }
            let page0 = layout.flip[base];
            let first = if chap == 4 { 8 } else { 0 };
            for i in first..16 {
                layout.mmap[base + i] = (page0 & 0xFFF0) + i as u16;
                layout.perm[base + i] = (page0 & 7) as u8;
            }
        }
    }
    if !paged.is_empty() {
        notes.push("Mattel paged segments flip to page 0 at reset".to_string());
    }
    let mut preloads = Vec::new();
    for p in &cfg.preload {
        let data = slice(p.lo, p.hi)?;
        layout.load(p.at, data);
        preloads.push(Preload {
            at: p.at,
            words: data.to_vec(),
        });
    }
    for a in &cfg.memattr {
        let bits = match a.kind {
            MemKind::Rom => READ,
            MemKind::Ram => READ | WRITE,
            MemKind::Wom => WRITE,
        } | if a.width == 8 && a.kind != MemKind::Rom {
            NARROW
        } else {
            0
        };
        layout.grant(a.range, bits);
    }
    for r in &cfg.bankswitch {
        let lo = r.lo & !0x07FF;
        let hi = r.hi | 0x07FF;
        layout.grant(Range { lo, hi }, BANKSW);
    }
    let features = features(cfg, &mut notes);
    Ok(Placed {
        layout,
        segments,
        preloads,
        features,
        notes,
    })
}

/// The features the CFG's `[vars]` ask for, with jzIntv's defaults and its
/// mapping of the old `ecs`, `voice` and `intv2` switches.
fn features(cfg: &Cfg, notes: &mut Vec<String>) -> Features {
    let mut f = Features::default();
    let num = |n: &str| cfg.var(n).and_then(|v| crate::cfg::number(v).ok());
    if let Some(v) = num("ecs") {
        f.ecs = if v != 0 {
            Compat::Requires
        } else {
            Compat::Tolerates
        };
    }
    if let Some(v) = num("voice") {
        f.voice = if v != 0 {
            Compat::Enhanced
        } else {
            Compat::Tolerates
        };
    }
    if let Some(v) = num("intv2") {
        f.intv2 = if v != 0 {
            Compat::Tolerates
        } else {
            Compat::Incompatible
        };
    }
    for (name, slot) in [
        ("ecs_compat", &mut f.ecs),
        ("voice_compat", &mut f.voice),
        ("intv2_compat", &mut f.intv2),
        ("kc_compat", &mut f.kc),
        ("tv_compat", &mut f.tv),
    ] {
        if let Some(v) = num(name) {
            *slot = Compat::from_code(v as u8);
        }
    }
    let accel = num("jlp_accel").or_else(|| num("jlp"));
    let flash = num("jlp_flash");
    f.jlp_accel = match (accel, flash) {
        (Some(a), Some(fl)) if a == 1 && fl > 0 => 3,
        (Some(a), _) => (a & 3) as u8,
        (None, Some(fl)) if fl > 0 => 2,
        _ => 0,
    };
    f.jlp_flash = match (accel, flash) {
        (_, Some(fl)) => fl.min(682) as u16,
        (Some(a), None) if a >= 2 => 4,
        _ => 0,
    };
    if flash.is_some_and(|fl| fl > 682) {
        notes.push("jlp_flash above 682 sectors, clamped".to_string());
    }
    f.lto_mapper = num("lto_mapper").is_some_and(|v| v != 0);
    f
}
