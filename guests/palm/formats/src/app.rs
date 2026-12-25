//! The resources of a 68k application, read together: `code 0`, the code
//! segments, `data 0`, `pref 0`, the version and name strings, and the
//! resources that are only listed for now (icons and bitmaps, `rloc`, ARM
//! code).

use crate::code::{Code0, Pref};
use crate::data0::Data0;
use crate::db::{Database, Resource};
use crate::error::Result;
use crate::header::{FourCc, latin1};

/// Type `code`: 68k code; id 0 is the A5 world and jump table.
pub const CODE: FourCc = FourCc::new(b"code");
/// Type `data`: the initialised globals.
pub const DATA: FourCc = FourCc::new(b"data");
/// Type `pref`: the launch preferences.
pub const PREF: FourCc = FourCc::new(b"pref");
/// Type `tver`: the version string.
pub const TVER: FourCc = FourCc::new(b"tver");
/// Type `tAIN`: the application name for the launcher.
pub const TAIN: FourCc = FourCc::new(b"tAIN");
/// Type `tAIB`: the launcher icon.
pub const TAIB: FourCc = FourCc::new(b"tAIB");
/// Type `Tbmp`: a bitmap.
pub const TBMP: FourCc = FourCc::new(b"Tbmp");
/// Type `rloc`: relocations written by GCC toolchains.
pub const RLOC: FourCc = FourCc::new(b"rloc");
/// Type `ARMC`: ARM native code.
pub const ARMC_UPPER: FourCc = FourCc::new(b"ARMC");
/// Type `armc`: ARM native code.
pub const ARMC_LOWER: FourCc = FourCc::new(b"armc");

/// What an application's resources say.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct App {
    /// `code 0`, when present.
    pub code0: Option<Code0>,
    /// The ids and sizes of `code 1` and up.
    pub segments: Vec<(u16, usize)>,
    /// `data 0`, when present.
    pub data0: Option<Data0>,
    /// `pref 0`, when present.
    pub pref: Option<Pref>,
    /// The first `tver`, decoded.
    pub version: Option<String>,
    /// The first `tAIN`, decoded.
    pub name: Option<String>,
    /// The ids of `tAIB` resources.
    pub icons: Vec<u16>,
    /// The ids of `Tbmp` resources.
    pub bitmaps: Vec<u16>,
    /// The ids of `rloc` resources.
    pub rloc: Vec<u16>,
    /// The type, id and size of `ARMC` and `armc` resources.
    pub arm: Vec<(FourCc, u16, usize)>,
}

fn ids(db: &Database, kind: FourCc) -> Vec<u16> {
    db.resources()
        .iter()
        .filter(|r| r.kind == kind)
        .map(|r| r.id)
        .collect()
}

fn first(db: &Database, kind: FourCc) -> Option<&Resource> {
    db.resources().iter().find(|r| r.kind == kind)
}

impl App {
    /// Read the application resources of `db`.
    ///
    /// coverage: palm/resources code data pref rloc tver tAIN tAIB Tbmp ARMC armc
    ///
    /// # Errors
    ///
    /// `code 0`, `data 0` or `pref 0` is malformed.
    pub fn read(db: &Database) -> Result<App> {
        let code0 = db
            .resource(CODE, 0)
            .map(|r| Code0::parse(&r.data))
            .transpose()?;
        let data0 = db
            .resource(DATA, 0)
            .map(|r| Data0::parse(&r.data))
            .transpose()?;
        let pref = db
            .resource(PREF, 0)
            .map(|r| Pref::parse(&r.data))
            .transpose()?;
        let mut segments: Vec<(u16, usize)> = db
            .resources()
            .iter()
            .filter(|r| r.kind == CODE && r.id != 0)
            .map(|r| (r.id, r.data.len()))
            .collect();
        segments.sort_unstable();
        Ok(App {
            code0,
            segments,
            data0,
            pref,
            version: first(db, TVER).map(|r| latin1(&r.data)),
            name: first(db, TAIN).map(|r| latin1(&r.data)),
            icons: ids(db, TAIB),
            bitmaps: ids(db, TBMP),
            rloc: ids(db, RLOC),
            arm: db
                .resources()
                .iter()
                .filter(|r| r.kind == ARMC_UPPER || r.kind == ARMC_LOWER)
                .map(|r| (r.kind, r.id, r.data.len()))
                .collect(),
        })
    }
}
