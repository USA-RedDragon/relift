//! Font backends: reading a game's font into outlines, and writing it back
//! with glyphs added. One backend so far, the OpenType CFF writer ([`cff`]),
//! used for any OpenType font (CFF or TrueType outlines in): the output is
//! always a CFF-flavoured OpenType font (`OTTO`).
//!
//! The written font keeps the source's glyphs at their ids, appends the new
//! ones, and gives each code point in `singles` a cmap format 4 segment of
//! its own mapped by idDelta alone, so pointing that code at any other glyph
//! is a two-byte write (the overlay's runs, [`crate::overlay`]).

pub mod cff;

use std::collections::{BTreeMap, BTreeSet};
use std::fmt;

use read_fonts::types::{GlyphId, Tag};
use read_fonts::{FontRef, TableProvider};
use skrifa::MetadataProvider;
use skrifa::instance::{LocationRef, Size};
use skrifa::outline::{DrawSettings, OutlinePen};

use crate::outline::{Contour, Edge, Outline, Point, pt};

/// Why a font could not be read or written.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Error {
    /// The source font is malformed or lacks a table.
    Read(String),
    /// The written font would break a format limit.
    Write(String),
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Read(e) => write!(f, "reading the font: {e}"),
            Error::Write(e) => write!(f, "writing the font: {e}"),
        }
    }
}

impl std::error::Error for Error {}

fn read<T>(r: Result<T, read_fonts::ReadError>) -> Result<T, Error> {
    r.map_err(|e| Error::Read(e.to_string()))
}

#[derive(Default)]
struct Pen {
    out: Outline,
    at: Point,
}

impl Pen {
    fn edge(&mut self, e: Edge, to: Point) {
        if let Some(c) = self.out.contours.last_mut() {
            c.edges.push(e);
        }
        self.at = to;
    }
}

impl OutlinePen for Pen {
    fn move_to(&mut self, x: f32, y: f32) {
        self.at = pt(x, y);
        self.out.contours.push(Contour {
            start: self.at,
            edges: Vec::new(),
        });
    }
    fn line_to(&mut self, x: f32, y: f32) {
        self.edge(Edge::Line(pt(x, y)), pt(x, y));
    }
    fn quad_to(&mut self, cx: f32, cy: f32, x: f32, y: f32) {
        let a = self.at;
        let c1 = pt(a.x + (cx - a.x) * 2.0 / 3.0, a.y + (cy - a.y) * 2.0 / 3.0);
        let c2 = pt(x + (cx - x) * 2.0 / 3.0, y + (cy - y) * 2.0 / 3.0);
        self.edge(Edge::Cubic(c1, c2, pt(x, y)), pt(x, y));
    }
    fn curve_to(&mut self, cx0: f32, cy0: f32, cx1: f32, cy1: f32, x: f32, y: f32) {
        self.edge(Edge::Cubic(pt(cx0, cy0), pt(cx1, cy1), pt(x, y)), pt(x, y));
    }
    fn close(&mut self) {}
}

/// A font read into outlines: what the backends write from, and where drawn labels take their letters.
pub struct FontOutlines {
    /// Units per em.
    pub units_per_em: u16,
    /// Each glyph: name, outline (font units), advance.
    pub glyphs: Vec<(String, Outline, f32)>,
    /// The code point to glyph id mapping (BMP and beyond).
    pub cmap: BTreeMap<u32, u16>,
}

impl FontOutlines {
    /// Reads every glyph of an OpenType or TrueType font.
    ///
    /// # Errors
    ///
    /// The font cannot be parsed or a glyph's outline cannot be drawn.
    pub fn read(data: &[u8]) -> Result<FontOutlines, Error> {
        let font = read(FontRef::new(data))?;
        let count = read(font.maxp())?.num_glyphs();
        let upem = read(font.head())?.units_per_em();
        let outlines = font.outline_glyphs();
        let metrics = font.glyph_metrics(Size::unscaled(), LocationRef::default());
        let names = font.glyph_names();
        let mut seen = BTreeSet::new();
        let mut glyphs = Vec::with_capacity(usize::from(count));
        for g in 0..u32::from(count) {
            let gid = GlyphId::new(g);
            let mut pen = Pen::default();
            if let Some(o) = outlines.get(gid) {
                o.draw(
                    DrawSettings::unhinted(Size::unscaled(), LocationRef::default()),
                    &mut pen,
                )
                .map_err(|e| Error::Read(format!("glyph {g}: {e}")))?;
            }
            let mut name = names
                .get(gid)
                .map(|n| n.as_str().to_string())
                .filter(|n| !n.is_empty())
                .unwrap_or_else(|| format!("glyph{g}"));
            if g == 0 {
                name = ".notdef".into();
            }
            if !seen.insert(name.clone()) {
                name = format!("{name}.{g}");
                seen.insert(name.clone());
            }
            glyphs.push((name, pen.out, metrics.advance_width(gid).unwrap_or(0.0)));
        }
        let cmap = font
            .charmap()
            .mappings()
            .filter_map(|(c, g)| u16::try_from(g.to_u32()).ok().map(|g| (c, g)))
            .collect();
        Ok(FontOutlines {
            units_per_em: upem,
            glyphs,
            cmap,
        })
    }

    /// The glyph a code point maps to.
    pub fn glyph_of(&self, code: u32) -> Option<&(String, Outline, f32)> {
        self.cmap
            .get(&code)
            .and_then(|&g| self.glyphs.get(usize::from(g)))
    }
}

/// A glyph to add.
#[derive(Clone, Debug)]
pub struct NewGlyph {
    /// Its name (made unique if the font has it already).
    pub name: String,
    /// Its outline in the font's units.
    pub outline: Outline,
    /// Its advance width.
    pub advance: u16,
}

/// A written font.
#[derive(Clone, Debug)]
pub struct Built {
    /// The OpenType font.
    pub bytes: Vec<u8>,
    /// The id of the first added glyph; the rest follow in order.
    pub first_new: u16,
    /// For each code point of `singles`: where its segment's idDelta (u16, big-endian) is in `bytes`.
    pub delta_at: BTreeMap<u32, usize>,
    pub(crate) full_at: BTreeMap<u32, usize>,
}

impl Built {
    /// The idDelta that points code `code` at glyph `gid`.
    pub fn delta(code: u32, gid: u16) -> [u8; 2] {
        (u32::from(gid).wrapping_sub(code) as u16).to_be_bytes()
    }
}

const COPIED: [&[u8; 4]; 9] = [
    b"head", b"hhea", b"OS/2", b"name", b"GDEF", b"GSUB", b"GPOS", b"BASE", b"kern",
];

type CmapOffsets = BTreeMap<u32, usize>;

/// The cmap table: one format 4 subtable for (0, 3) and (3, 1); runs of codes with consecutive glyphs share a segment,
/// each code of `singles` has its own. Also the offset of each single's idDelta in the table.
fn cmap(
    mapping: &BTreeMap<u32, u16>,
    singles: &BTreeSet<u32>,
) -> Result<(Vec<u8>, CmapOffsets, CmapOffsets), Error> {
    let mut segs: Vec<(u16, u16, u16)> = Vec::new();
    for (&c, &g) in mapping.range(..0xFFFF) {
        let c16 = c as u16;
        let delta = g.wrapping_sub(c16);
        match segs.last_mut() {
            Some(last)
                if !singles.contains(&c)
                    && !singles.contains(&u32::from(last.1))
                    && u32::from(last.1) + 1 == c
                    && last.2 == delta =>
            {
                last.1 = c16;
            }
            _ => segs.push((c16, c16, delta)),
        }
    }
    segs.push((0xFFFF, 0xFFFF, 1));
    let n = segs.len();
    let len = 16 + 8 * n;
    if len > 0xFFFF {
        return Err(Error::Write(format!(
            "{n} cmap segments do not fit a format 4 subtable"
        )));
    }
    let search = 2 * (1usize << (usize::BITS - 1 - n.leading_zeros()));
    let full = mapping.range(0xffff..).next().is_some();
    let records = if full { 4u16 } else { 2 };
    let start = 4 + 8 * u32::from(records);
    let mut t = vec![0, 0];
    t.extend_from_slice(&records.to_be_bytes());
    for (platform, encoding, wide) in [
        (0u16, 3u16, false),
        (0, 4, true),
        (3, 1, false),
        (3, 10, true),
    ] {
        if wide && !full {
            continue;
        }
        t.extend_from_slice(&platform.to_be_bytes());
        t.extend_from_slice(&encoding.to_be_bytes());
        let offset = if wide { start + len as u32 } else { start };
        t.extend_from_slice(&offset.to_be_bytes());
    }
    let w = |t: &mut Vec<u8>, v: usize| t.extend_from_slice(&(v as u16).to_be_bytes());
    w(&mut t, 4);
    w(&mut t, len);
    w(&mut t, 0);
    w(&mut t, 2 * n);
    w(&mut t, search);
    w(&mut t, (search / 2).trailing_zeros() as usize);
    w(&mut t, 2 * n - search);
    for s in &segs {
        w(&mut t, usize::from(s.1));
    }
    w(&mut t, 0);
    for s in &segs {
        w(&mut t, usize::from(s.0));
    }
    let deltas = t.len();
    let mut at = BTreeMap::new();
    for (i, s) in segs.iter().enumerate() {
        if singles.contains(&u32::from(s.0)) && s.0 == s.1 && s.0 != 0xFFFF {
            at.insert(u32::from(s.0), deltas + 2 * i);
        }
        w(&mut t, usize::from(s.2));
    }
    for _ in &segs {
        w(&mut t, 0);
    }
    let mut wide_at = BTreeMap::new();
    if full {
        let mut groups: Vec<(u32, u32, u32)> = Vec::new();
        for (&code, &glyph) in mapping {
            let gid = u32::from(glyph);
            if let Some((first, last, base)) = groups.last_mut()
                && !singles.contains(&code)
                && !singles.contains(last)
                && last.checked_add(1) == Some(code)
                && code - *first == gid.wrapping_sub(*base)
            {
                *last = code;
            } else {
                groups.push((code, code, gid));
            }
        }
        let count = groups.len() as u32;
        for field in [12u32 << 16, 16 + count * 12, 0, count] {
            t.extend_from_slice(&field.to_be_bytes());
        }
        for (first, last, gid) in groups {
            t.extend_from_slice(&first.to_be_bytes());
            t.extend_from_slice(&last.to_be_bytes());
            if singles.contains(&first) {
                wide_at.insert(first, t.len());
            }
            t.extend_from_slice(&gid.to_be_bytes());
        }
    }
    Ok((t, at, wide_at))
}

fn table_offset(font: &[u8], tag: &[u8; 4]) -> Option<usize> {
    let n = usize::from(u16::from_be_bytes([*font.get(4)?, *font.get(5)?]));
    (0..n).find_map(|i| {
        let r = font.get(12 + 16 * i..28 + 16 * i)?;
        (&r[..4] == tag).then(|| u32::from_be_bytes([r[8], r[9], r[10], r[11]]) as usize)
    })
}

/// A new font of an empty `.notdef` then `glyphs` (ids from 1) mapping `codes`, `units_per_em` to the em,
/// ascending `ascent` and descending `descent` (negative) from the baseline: a font made from nothing, for a game
/// that has none to start from and for tests.
///
/// # Errors
///
/// The glyphs break a format limit.
pub fn new_font(
    units_per_em: u16,
    ascent: i16,
    descent: i16,
    glyphs: &[NewGlyph],
    codes: &BTreeMap<u32, u16>,
) -> Result<Vec<u8>, Error> {
    let mut head = Vec::with_capacity(54);
    for v in [0x0001_0000u32, 0x0001_0000, 0, 0x5F0F_3CF5] {
        head.extend_from_slice(&v.to_be_bytes());
    }
    head.extend_from_slice(&3u16.to_be_bytes());
    head.extend_from_slice(&units_per_em.to_be_bytes());
    head.extend_from_slice(&[0u8; 16]);
    head.extend_from_slice(&[0u8; 8]);
    for v in [0u16, 8, 2, 0, 0] {
        head.extend_from_slice(&v.to_be_bytes());
    }
    let mut hhea = Vec::with_capacity(36);
    hhea.extend_from_slice(&0x0001_0000u32.to_be_bytes());
    for v in [ascent, descent, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0] {
        hhea.extend_from_slice(&v.to_be_bytes());
    }
    let mut b = write_fonts::FontBuilder::new();
    b.add_raw(Tag::new(b"head"), head);
    b.add_raw(Tag::new(b"hhea"), hhea);
    b.add_raw(Tag::new(b"maxp"), vec![0, 0, 0x50, 0, 0, 1]);
    b.add_raw(Tag::new(b"hmtx"), vec![0, 0, 0, 0]);
    b.add_raw(
        Tag::new(b"cmap"),
        cmap(&BTreeMap::new(), &BTreeSet::new())?.0,
    );
    b.add_raw(
        Tag::new(b"CFF "),
        cff::table(
            "New",
            &[cff::CffGlyph {
                name: ".notdef".into(),
                outline: Outline::new(),
                advance: 0,
            }],
            [0; 4],
        ),
    );
    let empty = b.build();
    Ok(add_glyphs(&empty, glyphs, codes, &BTreeSet::new())?.bytes)
}

/// `source` (an OpenType or TrueType font) written as a CFF OpenType font with `extra` appended. `codes` overlays the
/// source's Unicode mappings (code point to glyph id, with new ids counting on from the source's). The output writes
/// a BMP format 4 cmap and, when needed to preserve supplementary mappings, a full Unicode format 12 cmap. Each
/// mapped code point in `singles` gets its own format 4 segment.
///
/// # Errors
///
/// The source cannot be read, a single is unmapped, or the result breaks a format limit.
pub fn add_glyphs(
    source: &[u8],
    extra: &[NewGlyph],
    codes: &BTreeMap<u32, u16>,
    singles: &BTreeSet<u32>,
) -> Result<Built, Error> {
    let font = read(FontRef::new(source))?;
    if font.charmap().has_variant_map() {
        return Err(Error::Write(
            "unsupported Unicode variation sequences".into(),
        ));
    }
    for tag in [b"fvar", b"mort", b"morx", b"kerx", b"ankr"] {
        if font.table_data(Tag::new(tag)).is_some() {
            return Err(Error::Write(format!(
                "unsupported font table {}",
                String::from_utf8_lossy(tag)
            )));
        }
    }
    let src = FontOutlines::read(source)?;
    let first_new =
        u16::try_from(src.glyphs.len()).map_err(|_| Error::Write("too many glyphs".into()))?;
    let total = src.glyphs.len() + extra.len();
    if total > 0xFFFF {
        return Err(Error::Write(format!("{total} glyphs")));
    }
    let mut names: BTreeSet<String> = src.glyphs.iter().map(|g| g.0.clone()).collect();
    let mut glyphs: Vec<cff::CffGlyph> = src
        .glyphs
        .iter()
        .map(|(n, o, a)| cff::CffGlyph {
            name: n.clone(),
            outline: o.clone(),
            advance: a.round() as i32,
        })
        .collect();
    for (i, g) in extra.iter().enumerate() {
        let mut name = g.name.clone();
        if !names.insert(name.clone()) {
            name = format!("{name}.{}", usize::from(first_new) + i);
            names.insert(name.clone());
        }
        glyphs.push(cff::CffGlyph {
            name,
            outline: g.outline.clone(),
            advance: i32::from(g.advance),
        });
    }
    let mut bbox: Option<crate::outline::Bounds> = None;
    for g in &glyphs {
        if let Some(b) = g.outline.bounds() {
            bbox = Some(match bbox {
                None => b,
                Some(o) => crate::outline::Bounds {
                    x0: o.x0.min(b.x0),
                    y0: o.y0.min(b.y0),
                    x1: o.x1.max(b.x1),
                    y1: o.y1.max(b.y1),
                },
            });
        }
    }
    let bb = bbox.map_or([0; 4], |b| {
        [
            b.x0.floor() as i32,
            b.y0.floor() as i32,
            b.x1.ceil() as i32,
            b.y1.ceil() as i32,
        ]
    });
    let ps_name = font
        .localized_strings(read_fonts::types::NameId::POSTSCRIPT_NAME)
        .english_or_first()
        .map(|s| {
            s.chars()
                .filter(|c| c.is_ascii_graphic())
                .collect::<String>()
        })
        .filter(|s| !s.is_empty())
        .unwrap_or_else(|| "Prompts".into());

    let mut mapping: BTreeMap<u32, u16> = src.cmap.iter().map(|(&c, &g)| (c, g)).collect();
    for (&c, &g) in codes {
        if usize::from(g) >= total {
            return Err(Error::Write(format!(
                "U+{c:04X} maps to glyph {g}, past the {total} glyphs"
            )));
        }
        mapping.insert(c, g);
    }
    if let Some(c) = singles.iter().find(|c| !mapping.contains_key(c)) {
        return Err(Error::Write(format!(
            "U+{c:04X} has its own segment but maps to no glyph"
        )));
    }
    let (cmap_table, deltas, wide_at) = cmap(&mapping, singles)?;

    let mut out = write_fonts::FontBuilder::new();
    out.add_raw(Tag::new(b"CFF "), cff::table(&ps_name, &glyphs, bb));
    out.add_raw(Tag::new(b"cmap"), cmap_table);
    let mut hmtx = Vec::with_capacity(4 * glyphs.len());
    for g in &glyphs {
        let lsb = g.outline.bounds().map_or(0, |b| b.x0.round() as i32);
        hmtx.extend_from_slice(&(g.advance.clamp(0, 0xFFFF) as u16).to_be_bytes());
        hmtx.extend_from_slice(&(lsb.clamp(-32768, 32767) as i16).to_be_bytes());
    }
    out.add_raw(Tag::new(b"hmtx"), hmtx);
    let mut maxp = vec![0, 0, 0x50, 0];
    maxp.extend_from_slice(&(glyphs.len() as u16).to_be_bytes());
    out.add_raw(Tag::new(b"maxp"), maxp);
    let mut post = vec![0, 3, 0, 0];
    post.extend_from_slice(&[0u8; 28]);
    if let Some(p) = font.table_data(Tag::new(b"post")) {
        let b = p.as_bytes();
        if b.len() >= 32 {
            post[4..32].copy_from_slice(&b[4..32]);
        }
    }
    out.add_raw(Tag::new(b"post"), post);
    for tag in COPIED {
        let Some(data) = font.table_data(Tag::new(tag)) else {
            if !matches!(tag, b"head" | b"hhea") {
                continue;
            }
            return Err(Error::Read(format!(
                "no {} table",
                String::from_utf8_lossy(tag)
            )));
        };
        let mut b = data.as_bytes().to_vec();
        if tag == b"hhea" && b.len() >= 36 {
            let most = glyphs
                .iter()
                .map(|g| g.advance.clamp(0, 0xFFFF))
                .max()
                .unwrap_or(0) as u16;
            b[10..12].copy_from_slice(&most.to_be_bytes());
            b[34..36].copy_from_slice(&(glyphs.len() as u16).to_be_bytes());
        }
        if tag == b"head" && b.len() >= 54 {
            b[8..12].copy_from_slice(&[0; 4]);
            for (i, v) in bb.iter().enumerate() {
                let at = 36 + 2 * i;
                b[at..at + 2].copy_from_slice(&(*v).clamp(-32768, 32767).to_be_bytes()[2..]);
            }
        }
        out.add_raw(Tag::new(tag), b);
    }
    let bytes = out.build();
    let at = table_offset(&bytes, b"cmap")
        .ok_or_else(|| Error::Write("no cmap in the written font".into()))?;
    Ok(Built {
        full_at: wide_at.into_iter().map(|(c, o)| (c, at + o)).collect(),
        delta_at: deltas.into_iter().map(|(c, o)| (c, at + o)).collect(),
        bytes,
        first_new,
    })
}
