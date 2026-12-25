//! Database files built from parts, for tests and later stages; never app
//! or game data. [`database`] writes the header, the list, the two
//! placeholder bytes, the app info and sort info blocks and the entries in
//! that order, the layout every Palm writer uses, so
//! `Database::parse(&database(&db)) == db` for any `db` whose resource flag
//! matches its entries and whose unique ids fit 24 bits, and
//! `database(&Database::parse(b)) == b` for any file in that layout.

use crate::app::{ARMC_UPPER, CODE, DATA, NFNT, NFNT_EXTENDED, PREF, RLOC, TAIB, TAIN, TBMP, TVER};
use crate::bitmap::{Bitmap, Compression, Family, Pixels, Rgb};
use crate::category::CategoryInfo;
use crate::code::{Code0, JumpEntry, JumpTable, Pref};
use crate::data0::Data0;
use crate::date::PalmDate;
use crate::db::{
    APPL, CLPR, Database, Entries, PLACEHOLDER_LEN, PQA, RECORD_ENTRY_LEN, RESOURCE_ENTRY_LEN,
    Record, RecordAttributes, Resource,
};
use crate::font::Font;
use crate::header::{self, Attributes, FourCc, HEADER_LEN, Header};
use crate::pqa::PqaHeader;

/// The bytes of `db` with the usual two placeholder bytes after the list.
#[must_use]
pub fn database(db: &Database) -> Vec<u8> {
    database_with_gap(db, PLACEHOLDER_LEN)
}

/// The bytes of `db` with `gap` zero bytes between the list and the first
/// block. The resource flag is written from the kind of the entries.
#[must_use]
pub fn database_with_gap(db: &Database, gap: usize) -> Vec<u8> {
    let (resource, count, entry) = match &db.entries {
        Entries::Records(r) => (false, r.len(), RECORD_ENTRY_LEN),
        Entries::Resources(r) => (true, r.len(), RESOURCE_ENTRY_LEN),
    };
    let mut at = HEADER_LEN + count * entry + gap;
    let mut place = |b: &Option<Vec<u8>>| {
        b.as_ref().map_or(0, |v| {
            let o = at;
            at += v.len();
            o as u32
        })
    };
    let app_info = place(&db.app_info);
    let sort_info = place(&db.sort_info);
    let mut attributes = db.header.attributes.0 & !Attributes::RESOURCE_DB;
    if resource {
        attributes |= Attributes::RESOURCE_DB;
    }
    let mut out = Vec::new();
    header::write(
        &mut out,
        &db.header,
        attributes,
        app_info,
        sort_info,
        u16::try_from(count).unwrap_or(u16::MAX),
    );
    let mut body = Vec::new();
    match &db.entries {
        Entries::Records(rs) => {
            for r in rs {
                out.extend_from_slice(&((at + body.len()) as u32).to_be_bytes());
                out.push(r.attributes.0);
                out.extend_from_slice(&r.unique_id.to_be_bytes()[1..]);
                body.extend_from_slice(&r.data);
            }
        }
        Entries::Resources(rs) => {
            for r in rs {
                out.extend_from_slice(&r.kind.0);
                out.extend_from_slice(&r.id.to_be_bytes());
                out.extend_from_slice(&((at + body.len()) as u32).to_be_bytes());
                body.extend_from_slice(&r.data);
            }
        }
    }
    out.resize(out.len() + gap, 0);
    for b in [&db.app_info, &db.sort_info].into_iter().flatten() {
        out.extend_from_slice(b);
    }
    out.extend_from_slice(&body);
    out
}

/// A record database `name` of `kind` and `creator` with `records` (data,
/// category), ids from 1, the backup flag and fixed 1904-epoch dates.
#[must_use]
pub fn records(name: &str, kind: &[u8; 4], creator: &[u8; 4], records: &[(&[u8], u8)]) -> Database {
    let mut header = Header::named(name, FourCc::new(kind), FourCc::new(creator));
    header.attributes = Attributes(Attributes::BACKUP);
    header.version = 1;
    header.created = PalmDate(0xB8E0_0000);
    header.modified = PalmDate(0xB8E0_1000);
    header.unique_id_seed = records.len() as u32 + 1;
    Database {
        header,
        app_info: None,
        sort_info: None,
        entries: Entries::Records(
            records
                .iter()
                .enumerate()
                .map(|(i, (d, cat))| Record {
                    attributes: RecordAttributes(cat & 0x0f),
                    unique_id: i as u32 + 1,
                    data: d.to_vec(),
                })
                .collect(),
        ),
    }
}

/// A record database with the standard category block and `extra` bytes
/// after it as its app info.
#[must_use]
pub fn with_categories(mut db: Database, names: &[&str], extra: &[u8]) -> Database {
    let mut info = CategoryInfo::with_names(names).to_bytes();
    info.extend_from_slice(extra);
    db.app_info = Some(info);
    db
}

/// A web clipping: type `pqa `, creator `clpr`, the backup and
/// launchable-data flags, the launch header as app info and `pages` as
/// records.
#[must_use]
pub fn pqa(name: &str, launch: &PqaHeader, pages: &[&[u8]]) -> Database {
    let pages: Vec<(&[u8], u8)> = pages.iter().map(|p| (*p, 0)).collect();
    let mut db = records(name, &PQA.0, &CLPR.0, &pages);
    db.header.attributes = Attributes(Attributes::BACKUP | Attributes::LAUNCHABLE_DATA);
    db.app_info = Some(launch.to_bytes());
    db
}

/// A resource database `name` of `kind` and `creator` with `resources`.
#[must_use]
pub fn resources(
    name: &str,
    kind: &[u8; 4],
    creator: &[u8; 4],
    resources: &[(&[u8; 4], u16, &[u8])],
) -> Database {
    let mut header = Header::named(name, FourCc::new(kind), FourCc::new(creator));
    header.attributes = Attributes(Attributes::RESOURCE_DB | Attributes::BACKUP);
    header.version = 1;
    header.created = PalmDate(0xB8E0_0000);
    header.modified = PalmDate(0xB8E0_0000);
    Database {
        header,
        app_info: None,
        sort_info: None,
        entries: Entries::Resources(
            resources
                .iter()
                .map(|(k, id, d)| Resource {
                    kind: FourCc::new(k),
                    id: *id,
                    data: d.to_vec(),
                })
                .collect(),
        ),
    }
}

/// The `code 0` of [`app`]: 32 bytes above A5 plus a two-entry jump table,
/// 64 bytes of globals.
#[must_use]
pub fn app_code0() -> Code0 {
    Code0 {
        above_a5: 48,
        below_a5: 64,
        jump_table: Some(JumpTable {
            a5_offset: 32,
            entries: vec![
                JumpEntry::Unloaded {
                    offset: 0,
                    segment: 1,
                },
                JumpEntry::Unloaded {
                    offset: 0x10,
                    segment: 2,
                },
            ],
            trailer: Vec::new(),
        }),
    }
}

/// The `data 0` of [`app`]: globals at A5-64 and A5-16, nothing above A5.
#[must_use]
pub fn app_data0() -> Data0 {
    Data0::build(
        &[
            (-64, &[1, 2, 3, 4, 0, 0, 0, 0, 0, 0, 0xAA, 0xBB]),
            (-16, &[0, 0, 0, 0x2A]),
        ],
        &[0; 24],
    )
}

/// The `pref 0` of [`app`].
#[must_use]
pub fn app_pref() -> Pref {
    Pref {
        priority: 30,
        stack_size: 0x1000,
        minimum_heap: 0x2000,
    }
}

/// A 68k application `name` with creator `creator`: `code 0`, two code
/// segments (each `rts`-padded, not real code), `data 0`, `pref 0`, `tver`,
/// `tAIN`, a `tAIB` and a `Tbmp` (empty bytes, see [`art`] for real ones),
/// an `rloc` and an `ARMC`.
#[must_use]
pub fn app(name: &str, creator: &[u8; 4]) -> Database {
    let code0 = app_code0().to_bytes();
    let data0 = app_data0().to_bytes();
    let pref = app_pref().to_bytes();
    let seg1 = [0x4E, 0x75, 0x4E, 0x71];
    let seg2 = [[0x4E, 0x75]; 16].concat();
    let mut tain = name.as_bytes().to_vec();
    tain.push(0);
    let mut db = resources(
        name,
        &APPL.0,
        creator,
        &[
            (&CODE.0, 0, &code0),
            (&CODE.0, 1, &seg1),
            (&CODE.0, 2, &seg2),
            (&DATA.0, 0, &data0),
            (&PREF.0, 0, &pref),
            (&TVER.0, 1000, b"1.0\0"),
            (&TAIN.0, 1000, &tain),
            (&TAIB.0, 1000, &[0, 0]),
            (&TBMP.0, 1000, &[0, 0]),
            (&RLOC.0, 0, &[0, 0]),
            (&ARMC_UPPER.0, 1, &[0, 0, 0xA0, 0xE1]),
        ],
    );
    db.header.version = 1;
    db
}

/// A `width` by `height` test pattern of `depth`-bit pixels from `seed`:
/// stripes, a diagonal and runs, so every compression has repeats and
/// literals to code.
#[must_use]
pub fn pattern(width: u16, height: u16, depth: u8, seed: u16) -> Pixels {
    let mask = if depth == 16 {
        u16::MAX
    } else {
        (1u16 << depth) - 1
    };
    let mut data = Vec::new();
    for y in 0..height {
        for x in 0..width {
            let v = if x == y {
                mask
            } else if (x / 4) % 2 == 0 {
                seed.wrapping_add(y)
            } else {
                seed.wrapping_mul(31).wrapping_add(x.wrapping_mul(7) ^ y)
            };
            data.push(v & mask);
        }
    }
    Pixels {
        width,
        height,
        depth,
        data,
    }
}

/// A bitmap of [`pattern`] pixels in `version` with `compression`.
///
/// # Panics
///
/// The version, depth and compression do not go together (see
/// [`Bitmap::build`]).
#[must_use]
pub fn bitmap(version: u8, depth: u8, compression: Compression, width: u16, height: u16) -> Bitmap {
    Bitmap::build(
        &pattern(width, height, depth, u16::from(depth) + 3),
        version,
        compression,
    )
    .expect("a valid bitmap combination")
}

/// A version 1 bitmap with a four-entry colour table.
#[must_use]
pub fn bitmap_with_colors() -> Bitmap {
    let mut b = bitmap(1, 2, Compression::None, 8, 4);
    b.flags.0 |= crate::bitmap::BitmapFlags::HAS_COLOR_TABLE;
    b.color_table = Some(
        [(255, 0, 0), (0, 255, 0), (0, 0, 255), (9, 9, 9)]
            .iter()
            .enumerate()
            .map(|(i, &(r, g, b))| Rgb {
                index: i as u8,
                r,
                g,
                b,
            })
            .collect(),
    );
    b
}

/// A high-density version 3 bitmap: `density` and the pattern scaled from
/// a 16 by 16 low-density image.
///
/// # Panics
///
/// As [`bitmap`].
#[must_use]
pub fn bitmap_v3(depth: u8, compression: Compression, density: u16) -> Bitmap {
    let side = u16::try_from(16 * usize::from(density) / 72).unwrap_or(16);
    let mut b = bitmap(3, depth, compression, side, side);
    b.density = density;
    b
}

/// A full bitmap family: 1, 2, 4 and 8 bits at low density (versions 1,
/// 1, 2 and 2), then the dummy and 8 and 16 bits at double density
/// (version 3), mixing every compression.
#[must_use]
pub fn family() -> Family {
    Family::new(vec![
        bitmap(1, 1, Compression::ScanLine, 16, 16),
        bitmap(1, 2, Compression::None, 16, 16),
        bitmap(2, 4, Compression::Rle, 16, 16),
        bitmap(2, 8, Compression::PackBits, 16, 16),
        bitmap_v3(8, Compression::ScanLine, 144),
        bitmap_v3(16, Compression::PackBits, 144),
    ])
}

/// A glyph of `width` by `height` 1-bit pixels drawn from `code`: a frame
/// with the code's bits down the middle column.
#[must_use]
pub fn glyph(code: u8, width: u16, height: u16) -> Pixels {
    let mut data = Vec::new();
    for y in 0..height {
        for x in 0..width {
            let edge = y == 0 || y + 1 == height || x == 0;
            let mid = x == width / 2 && y >= 1 && (code >> ((y - 1) % 8)) & 1 == 1;
            data.push(u16::from(edge || mid) * u16::from(x + 1 < width));
        }
    }
    Pixels {
        width,
        height,
        depth: 1,
        data,
    }
}

/// A font of characters `first..first+count`, glyph widths cycling 3 to 7,
/// `height` rows, every fifth code missing; `densities` empty for `NFNT`,
/// or the strikes of an `nfnt`.
///
/// # Panics
///
/// Never for counts and heights that fit a 16-bit location table.
#[must_use]
pub fn font(first: u8, count: u8, height: u16, densities: &[u16]) -> Font {
    let glyphs: Vec<Option<Pixels>> = (0..count)
        .map(|i| (i % 5 != 4).then(|| glyph(first.wrapping_add(i), 3 + u16::from(i % 5), height)))
        .collect();
    Font::build(
        i16::from(first),
        i16::try_from(height).unwrap_or(0) - 2,
        &glyphs,
        &glyph(0xFF, 5, height),
        densities,
    )
    .expect("a valid synthetic font")
}

/// A resource database `name` with real art: `tAIB 1000` (a 1 and 8 bit
/// icon family), `Tbmp 1000` ([`family`]), `Tbmp 1001` (one version 1
/// bitmap with a colour table), `NFNT 128` and `nfnt 129` (low and double
/// density).
#[must_use]
pub fn art(name: &str, creator: &[u8; 4]) -> Database {
    let icon = Family::new(vec![
        bitmap(1, 1, Compression::None, 22, 22),
        bitmap(2, 8, Compression::Rle, 22, 22),
    ])
    .to_bytes();
    let fam = family().to_bytes();
    let one = Family::new(vec![bitmap_with_colors()]).to_bytes();
    let nfnt = font(32, 20, 11, &[]).to_bytes();
    let ext = font(32, 20, 11, &[72, 144]).to_bytes();
    resources(
        name,
        &APPL.0,
        creator,
        &[
            (&TAIB.0, 1000, &icon),
            (&TBMP.0, 1000, &fam),
            (&TBMP.0, 1001, &one),
            (&NFNT.0, 128, &nfnt),
            (&NFNT_EXTENDED.0, 129, &ext),
        ],
    )
}
