//! Database files built from parts, for tests and later stages; never app
//! or game data. [`database`] writes the header, the list, the two
//! placeholder bytes, the app info and sort info blocks and the entries in
//! that order, the layout every Palm writer uses, so
//! `Database::parse(&database(&db)) == db` for any `db` whose resource flag
//! matches its entries and whose unique ids fit 24 bits, and
//! `database(&Database::parse(b)) == b` for any file in that layout.

use crate::app::{ARMC_UPPER, CODE, DATA, PREF, RLOC, TAIB, TAIN, TBMP, TVER};
use crate::category::CategoryInfo;
use crate::code::{Code0, JumpEntry, JumpTable, Pref};
use crate::data0::Data0;
use crate::date::PalmDate;
use crate::db::{
    APPL, CLPR, Database, Entries, PLACEHOLDER_LEN, PQA, RECORD_ENTRY_LEN, RESOURCE_ENTRY_LEN,
    Record, RecordAttributes, Resource,
};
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
/// `tAIN`, a `tAIB` and a `Tbmp` (empty bytes), an `rloc` and an `ARMC`.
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
