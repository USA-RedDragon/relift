//! An OpenType `CFF ` table writer: one name-keyed font (not CID-keyed), every
//! glyph a Type 2 charstring of its outline with no hints and no subroutines.
//!
//! The layout follows Adobe's Technical Note #5176 (The Compact Font Format)
//! and #5177 (The Type 2 Charstring Format): the header, the Name, Top DICT,
//! String and Global Subr INDEXes, then the charset (format 0), the
//! CharStrings INDEX and the Private DICT. The Top DICT's offsets are written
//! as 5-byte integers so its size is known before the offsets are.

use crate::outline::{Edge, Outline, Point};

/// One glyph of the font.
#[derive(Clone, Debug)]
pub struct CffGlyph {
    /// Its PostScript name (unique in the font; glyph 0 is `.notdef`).
    pub name: String,
    /// Its outline in font units.
    pub outline: Outline,
    /// Its advance width in font units.
    pub advance: i32,
}

/// The number of standard strings (SIDs below this are the CFF spec's own).
const STANDARD_STRINGS: usize = 391;

fn index(items: &[Vec<u8>]) -> Vec<u8> {
    let mut out = Vec::new();
    out.extend_from_slice(&u16::try_from(items.len()).unwrap_or(u16::MAX).to_be_bytes());
    if items.is_empty() {
        return out;
    }
    let total: usize = items.iter().map(Vec::len).sum::<usize>() + 1;
    let size: u8 = match total {
        0..=0xFF => 1,
        0x100..=0xFFFF => 2,
        0x1_0000..=0xFF_FFFF => 3,
        _ => 4,
    };
    out.push(size);
    let mut at = 1usize;
    let put = |out: &mut Vec<u8>, v: usize| {
        let b = (v as u32).to_be_bytes();
        out.extend_from_slice(&b[4 - usize::from(size)..]);
    };
    put(&mut out, at);
    for i in items {
        at += i.len();
        put(&mut out, at);
    }
    for i in items {
        out.extend_from_slice(i);
    }
    out
}

fn dict_int(out: &mut Vec<u8>, v: i32) {
    match v {
        -107..=107 => out.push((v + 139) as u8),
        108..=1131 => {
            let w = v - 108;
            out.extend_from_slice(&[(w / 256 + 247) as u8, (w % 256) as u8]);
        }
        -1131..=-108 => {
            let w = -v - 108;
            out.extend_from_slice(&[(w / 256 + 251) as u8, (w % 256) as u8]);
        }
        -32768..=32767 => {
            out.push(28);
            out.extend_from_slice(&(v as i16).to_be_bytes());
        }
        _ => dict_int5(out, v),
    }
}

fn dict_int5(out: &mut Vec<u8>, v: i32) {
    out.push(29);
    out.extend_from_slice(&v.to_be_bytes());
}

fn cs_int(out: &mut Vec<u8>, v: i32) {
    match v {
        -107..=107 => out.push((v + 139) as u8),
        108..=1131 => {
            let w = v - 108;
            out.extend_from_slice(&[(w / 256 + 247) as u8, (w % 256) as u8]);
        }
        -1131..=-108 => {
            let w = -v - 108;
            out.extend_from_slice(&[(w / 256 + 251) as u8, (w % 256) as u8]);
        }
        _ => {
            out.push(28);
            out.extend_from_slice(&(v.clamp(-32768, 32767) as i16).to_be_bytes());
        }
    }
}

const RMOVETO: u8 = 21;
const RLINETO: u8 = 5;
const RRCURVETO: u8 = 8;
const ENDCHAR: u8 = 14;

/// The Type 2 charstring of an outline: the advance as the width operand of the first operator (nominalWidthX 0),
/// each contour a moveto then a line or curve per edge, coordinates rounded to whole units.
pub fn charstring(outline: &Outline, advance: i32) -> Vec<u8> {
    let mut out = Vec::new();
    let mut width = Some(advance);
    let mut at = (0i32, 0i32);
    let round = |p: Point| (p.x.round() as i32, p.y.round() as i32);
    let to = |out: &mut Vec<u8>, p: Point, at: &mut (i32, i32)| {
        let r = round(p);
        cs_int(out, r.0 - at.0);
        cs_int(out, r.1 - at.1);
        *at = r;
    };
    for c in &outline.contours {
        if let Some(w) = width.take() {
            cs_int(&mut out, w);
        }
        to(&mut out, c.start, &mut at);
        out.push(RMOVETO);
        let start = round(c.start);
        for (i, e) in c.edges.iter().enumerate() {
            match *e {
                Edge::Line(p) => {
                    if i + 1 == c.edges.len() && round(p) == start {
                        continue;
                    }
                    to(&mut out, p, &mut at);
                    out.push(RLINETO);
                }
                Edge::Cubic(a, b, p) => {
                    to(&mut out, a, &mut at);
                    to(&mut out, b, &mut at);
                    to(&mut out, p, &mut at);
                    out.push(RRCURVETO);
                }
            }
        }
    }
    if let Some(w) = width {
        cs_int(&mut out, w);
    }
    out.push(ENDCHAR);
    out
}

/// The `CFF ` table of `glyphs` (glyph 0 first, normally `.notdef`) under the PostScript name `name`, with the font
/// box `bbox` (left, bottom, right, top).
pub fn table(name: &str, glyphs: &[CffGlyph], bbox: [i32; 4]) -> Vec<u8> {
    let names: Vec<Vec<u8>> = glyphs
        .iter()
        .skip(1)
        .map(|g| g.name.as_bytes().to_vec())
        .collect();
    let strings = index(&names);
    let gsubrs = index(&[]);
    let mut charset = vec![0u8];
    for i in 0..names.len() {
        charset.extend_from_slice(&((STANDARD_STRINGS + i) as u16).to_be_bytes());
    }
    let charstrings = index(
        &glyphs
            .iter()
            .map(|g| charstring(&g.outline, g.advance))
            .collect::<Vec<_>>(),
    );
    let mut private = Vec::new();
    dict_int(&mut private, 0);
    private.push(20);
    dict_int(&mut private, 0);
    private.push(21);

    let top = |charset_at: i32, charstrings_at: i32, private_at: i32| {
        let mut d = Vec::new();
        for v in bbox {
            dict_int5(&mut d, v);
        }
        d.push(5);
        dict_int5(&mut d, charset_at);
        d.push(15);
        dict_int5(&mut d, charstrings_at);
        d.push(17);
        dict_int5(&mut d, private.len() as i32);
        dict_int5(&mut d, private_at);
        d.push(18);
        d
    };
    let header = [1u8, 0, 4, 4];
    let name_index = index(&[name.as_bytes().to_vec()]);
    let top_len = index(&[top(0, 0, 0)]).len();
    let charset_at = header.len() + name_index.len() + top_len + strings.len() + gsubrs.len();
    let charstrings_at = charset_at + charset.len();
    let private_at = charstrings_at + charstrings.len();
    let top_index = index(&[top(
        charset_at as i32,
        charstrings_at as i32,
        private_at as i32,
    )]);
    let mut out = Vec::new();
    out.extend_from_slice(&header);
    out.extend_from_slice(&name_index);
    out.extend_from_slice(&top_index);
    out.extend_from_slice(&strings);
    out.extend_from_slice(&gsubrs);
    out.extend_from_slice(&charset);
    out.extend_from_slice(&charstrings);
    out.extend_from_slice(&private);
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn numbers_take_the_shortest_encoding() {
        let enc = |v| {
            let mut o = Vec::new();
            cs_int(&mut o, v);
            o
        };
        assert_eq!(enc(0), vec![139]);
        assert_eq!(enc(107), vec![246]);
        assert_eq!(enc(108), vec![247, 0]);
        assert_eq!(enc(-1131), vec![254, 255]);
        assert_eq!(enc(2000), vec![28, 0x07, 0xd0]);
    }

    #[test]
    fn an_empty_glyph_is_its_width_and_endchar() {
        assert_eq!(charstring(&Outline::new(), 500), vec![248, 136, ENDCHAR]);
    }

    #[test]
    fn an_index_counts_its_items_and_offsets_from_one() {
        assert_eq!(index(&[]), vec![0, 0]);
        assert_eq!(
            index(&[b"ab".to_vec(), b"c".to_vec()]),
            vec![0, 2, 1, 1, 3, 4, b'a', b'b', b'c']
        );
    }
}
