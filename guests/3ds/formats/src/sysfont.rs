//! relift's own system font: the BCFNT the runtime serves in place of the
//! console's shared font, built from the hand-drawn glyphs of
//! `guests/3ds/formats/sysfont/glyphs.txt` (MIT, like the rest of relift;
//! nothing is taken from a console or another font).
//!
//! The source holds blocks separated by blank lines. `U+XXXX` followed by
//! nine rows of `.` and `#` draws a glyph: rows 0 to 6 hold a capital,
//! lowercase letters start at row 2 and rows 7 and 8 are below the
//! baseline. A glyph with no `#` is blank and only advances. `mark NAME`
//! (or `mark NAME below`) followed by its rows draws an accent, and the
//! one-line block `U+XXXX = U+YYYY NAME` puts mark NAME over (or under)
//! glyph U+YYYY.
//!
//! In the font every glyph sits in a 12-row cell three rows down, so the
//! baseline is 10 rows from the top and accents over capitals fit in rows
//! 0 and 1. Each glyph advances one column more than it is wide. Printable
//! ASCII and U+00A0 to U+00FF are two direct maps; the other codes are one
//! scan map. U+FFFD is the replacement glyph.

use std::collections::BTreeMap;

use crate::bcfnt::{CharMap, CharWidth, Font, Mapping, Sheets, WidthBlock};
use crate::error::{Error, Result};

/// The glyph source.
pub const GLYPHS: &str = include_str!("../sysfont/glyphs.txt");

const ROWS: usize = 9;
const CELL_W: u8 = 7;
const CELL_H: u8 = 12;
const TOP: usize = 3;
const BASELINE: u8 = 10;
const SHEET_W: u16 = 128;
const SHEET_H: u16 = 256;
const A4: u16 = 0xB;
const REPLACEMENT: u32 = 0xFFFD;

type Bitmap = Vec<Vec<bool>>;

struct Mark {
    rows: Bitmap,
    below: bool,
}

fn code(s: &str) -> Result<u32> {
    s.strip_prefix("U+")
        .and_then(|h| u32::from_str_radix(h, 16).ok())
        .filter(|c| *c < 0x10000)
        .ok_or(Error::Malformed("a glyph code is not U+XXXX below U+10000"))
}

fn bitmap(rows: &[&str], n: Option<usize>) -> Result<Bitmap> {
    let w = rows.first().map_or(0, |r| r.len());
    if n.is_some_and(|n| rows.len() != n)
        || rows.is_empty()
        || rows
            .iter()
            .any(|r| r.len() != w || r.chars().any(|c| c != '.' && c != '#'))
        || w > usize::from(CELL_W)
    {
        return Err(Error::Malformed(
            "a glyph's rows are not a rectangle of . and #",
        ));
    }
    Ok(rows
        .iter()
        .map(|r| r.chars().map(|c| c == '#').collect())
        .collect())
}

fn compose(base: &Bitmap, mark: &Mark) -> Bitmap {
    let bw = base[0].len();
    let mw = mark.rows[0].len();
    let w = bw.max(mw);
    let mut cell = vec![vec![false; w]; usize::from(CELL_H)];
    for (y, row) in base.iter().enumerate() {
        for (x, on) in row.iter().enumerate() {
            cell[TOP + y][x] |= *on;
        }
    }
    let tall = base[..2].iter().any(|r| r.iter().any(|b| *b));
    let mh = mark.rows.len();
    let top = if mark.below {
        TOP + 7
    } else if tall {
        2usize.saturating_sub(mh)
    } else {
        4 - mh
    };
    let left = (w - mw).div_ceil(2);
    for (y, row) in mark.rows.iter().enumerate() {
        for (x, on) in row.iter().enumerate() {
            if let Some(r) = cell.get_mut(top + y) {
                r[left + x] |= *on;
            }
        }
    }
    cell
}

fn placed(base: &Bitmap) -> Bitmap {
    let mut cell = vec![vec![false; base[0].len()]; usize::from(CELL_H)];
    for (y, row) in base.iter().enumerate() {
        cell[TOP + y].clone_from(row);
    }
    cell
}

fn read(src: &str) -> Result<BTreeMap<u32, Bitmap>> {
    let mut drawn = BTreeMap::new();
    let mut marks = BTreeMap::new();
    let mut composed = Vec::new();
    for block in src.split("\n\n") {
        let lines: Vec<&str> = block.lines().filter(|l| !l.is_empty()).collect();
        let Some((head, rows)) = lines.split_first() else {
            continue;
        };
        let words: Vec<&str> = head.split_whitespace().collect();
        match words.as_slice() {
            ["mark", name, rest @ ..] => {
                let below = match rest {
                    [] => false,
                    ["below"] => true,
                    _ => return Err(Error::Malformed("a mark line is mark NAME [below]")),
                };
                marks.insert(
                    name.to_string(),
                    Mark {
                        rows: bitmap(rows, None)?,
                        below,
                    },
                );
            }
            [c, "=", base, name] if rows.is_empty() => {
                composed.push((code(c)?, code(base)?, name.to_string()));
            }
            [c] => {
                if drawn.insert(code(c)?, bitmap(rows, Some(ROWS))?).is_some() {
                    return Err(Error::Malformed("a glyph is drawn twice"));
                }
            }
            _ => {
                return Err(Error::Malformed(
                    "a block starts with neither U+XXXX nor mark",
                ));
            }
        }
    }
    let mut cells: BTreeMap<u32, Bitmap> = drawn.iter().map(|(c, b)| (*c, placed(b))).collect();
    for (c, base, name) in composed {
        let b = drawn
            .get(&base)
            .ok_or(Error::Malformed("a composed glyph's base is not drawn"))?;
        let m = marks
            .get(&name)
            .ok_or(Error::Malformed("a composed glyph's mark is not drawn"))?;
        if cells.insert(c, compose(b, m)).is_some() {
            return Err(Error::Malformed("a glyph is drawn twice"));
        }
    }
    Ok(cells)
}

fn tile_a4(w: u32, h: u32, alpha: impl Fn(u32, u32) -> bool) -> Vec<u8> {
    let mut out = vec![0u8; (w * h / 2) as usize];
    for y in 0..h {
        for x in 0..w {
            if !alpha(x, y) {
                continue;
            }
            let mut m = 0;
            for b in 0..3 {
                m |= ((x & 7) >> b & 1) << (2 * b) | ((y & 7) >> b & 1) << (2 * b + 1);
            }
            let n = ((y / 8) * (w / 8) + x / 8) * 64 + m;
            out[(n / 2) as usize] |= 0xF << (4 * (n & 1));
        }
    }
    out
}

/// Builds the font from a glyph source.
pub fn build(src: &str) -> Result<Font> {
    let cells = read(src)?;
    let groups: [Vec<u32>; 3] = [
        (0x20..0x7F).collect(),
        (0xA0..0x100).collect(),
        cells
            .keys()
            .copied()
            .filter(|c| !(0x20..0x7F).contains(c) && !(0xA0..0x100).contains(c))
            .collect(),
    ];
    let order: Vec<u32> = groups.iter().flatten().copied().collect();
    let per_row = (SHEET_W - 1) / u16::from(CELL_W + 1);
    let rows = (SHEET_H - 1) / u16::from(CELL_H + 1);
    if order.len() > usize::from(per_row * rows) {
        return Err(Error::Unsupported("more glyphs than one sheet holds"));
    }
    let mut glyphs = Vec::with_capacity(order.len());
    for c in &order {
        glyphs.push(cells.get(c).ok_or(Error::Malformed(
            "a printable ASCII or Latin-1 glyph is missing",
        ))?);
    }
    let widths: Vec<CharWidth> = glyphs
        .iter()
        .map(|g| {
            let w = g[0].len() as u8;
            let ink = g.iter().any(|r| r.iter().any(|b| *b));
            CharWidth {
                left: 0,
                glyph_width: if ink { w } else { 0 },
                char_width: w + 1,
            }
        })
        .collect();
    let mut lit = vec![false; usize::from(SHEET_W) * usize::from(SHEET_H)];
    for (i, g) in glyphs.iter().enumerate() {
        let x0 = (i % usize::from(per_row)) * usize::from(CELL_W + 1) + 1;
        let y0 = (i / usize::from(per_row)) * usize::from(CELL_H + 1) + 1;
        for (y, row) in g.iter().enumerate() {
            for (x, on) in row.iter().enumerate() {
                lit[(y0 + y) * usize::from(SHEET_W) + x0 + x] = *on;
            }
        }
    }
    let sheet = tile_a4(u32::from(SHEET_W), u32::from(SHEET_H), |x, y| {
        lit[(y * u32::from(SHEET_W) + x) as usize]
    });
    let index = |c: u32| order.iter().position(|o| *o == c).map(|i| i as u16);
    let alter = index(REPLACEMENT).ok_or(Error::Malformed("U+FFFD is not drawn"))?;
    let extra = &groups[2];
    let mut maps = vec![
        CharMap {
            first: 0x20,
            last: 0x7E,
            mapping: Mapping::Direct(0),
        },
        CharMap {
            first: 0xA0,
            last: 0xFF,
            mapping: Mapping::Direct(0x5F),
        },
    ];
    if let (Some(first), Some(last)) = (extra.first(), extra.last()) {
        maps.push(CharMap {
            first: *first as u16,
            last: *last as u16,
            mapping: Mapping::Scan(
                extra
                    .iter()
                    .enumerate()
                    .map(|(i, c)| (*c as u16, (groups[0].len() + groups[1].len() + i) as u16))
                    .collect(),
            ),
        });
    }
    let max = widths.iter().map(|w| w.char_width).max().unwrap_or(0);
    Ok(Font {
        font_type: 1,
        line_feed: CELL_H + 2,
        alter_char: alter,
        default_width: widths[usize::from(alter)],
        encoding: 1,
        height: CELL_H,
        width: CELL_W,
        ascent: BASELINE,
        sheets: Sheets {
            cell_width: CELL_W,
            cell_height: CELL_H,
            baseline: BASELINE,
            max_char_width: max,
            format: A4,
            per_row,
            rows,
            width: SHEET_W,
            height: SHEET_H,
            data: vec![sheet],
        },
        widths: vec![WidthBlock { first: 0, widths }],
        maps,
    })
}

/// The number of glyphs of a font: the widths its CWDH blocks hold.
pub fn glyph_count(f: &Font) -> usize {
    f.widths.iter().map(|w| w.widths.len()).sum()
}

/// The runtime's C asset for `font`: its BCFNT bytes and the offsets of the
/// pointer words a loader relocates.
pub fn c_source(font: &Font) -> String {
    let (bytes, ptrs) = font.layout();
    let mut s = String::from(
        "/**\n * @file sysfont.c\n * @brief relift's own 3DS system font: a BCFNT of original glyphs drawn for relift,\n * MIT like the rest of the runtime. Generated by\n * `cargo run -p relift-3ds-formats --example sysfont > runtime/guests/3ds/sysfont.c`\n * from guests/3ds/formats/sysfont/glyphs.txt; do not edit.\n */\n#include \"sysfont.h\"\n\n",
    );
    s += &format!("const uint32_t ctr_sysfont_size = {};\n\n", bytes.len());
    s += &format!("const uint8_t ctr_sysfont[{}] = {{\n", bytes.len());
    for line in bytes.chunks(16) {
        let body: Vec<String> = line.iter().map(|b| format!("0x{b:02X}")).collect();
        s += &format!("    {},\n", body.join(", "));
    }
    s += "};\n\n";
    s += &format!(
        "const uint32_t ctr_sysfont_pointer_count = {};\n\n",
        ptrs.len()
    );
    s += &format!("const uint32_t ctr_sysfont_pointers[{}] = {{\n", ptrs.len());
    for line in ptrs.chunks(8) {
        let body: Vec<String> = line.iter().map(|p| format!("0x{p:X}u")).collect();
        s += &format!("    {},\n", body.join(", "));
    }
    s += "};\n";
    s
}
