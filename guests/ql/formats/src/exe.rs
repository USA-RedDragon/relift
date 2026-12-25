//! Code images: the QDOS job header that `EXEC` starts, the header of a ROM
//! the system finds by its `$4AFB0001` flag (a cartridge at `$C000` or an
//! expansion ROM) with its SuperBASIC procedure and function tables, and
//! the user-supplied system ROM.

use crate::error::{Error, Result};

/// The word a job header and a ROM header start their flag with.
pub const FLAG: u16 = 0x4afb;
/// The long word a ROM starts with.
pub const ROM_FLAG: u32 = 0x4afb_0001;

fn be16(b: &[u8], at: usize) -> Option<u16> {
    Some(u16::from_be_bytes([*b.get(at)?, *b.get(at + 1)?]))
}

fn be32(b: &[u8], at: usize) -> Option<u32> {
    Some(u32::from_be_bytes([
        *b.get(at)?,
        *b.get(at + 1)?,
        *b.get(at + 2)?,
        *b.get(at + 3)?,
    ]))
}

fn text(b: &[u8]) -> String {
    b.iter()
        .map(|&c| {
            if (0x20..0x7f).contains(&c) {
                char::from(c)
            } else {
                '?'
            }
        })
        .collect()
}

fn string_at(b: &[u8], at: usize, what: &str) -> Result<String> {
    let n = usize::from(be16(b, at).ok_or_else(|| Error::BadRom(format!("{what}: no length")))?);
    let s = b
        .get(at + 2..at + 2 + n)
        .ok_or_else(|| Error::BadRom(format!("{what}: {n} bytes past the end")))?;
    Ok(text(s))
}

/// The header of a job: code starts at byte 0 (usually a branch over the
/// header), the flag `$4AFB` at byte 6 and the job name after it.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Job {
    /// The job name.
    pub name: String,
}

impl Job {
    /// Read a job header.
    ///
    /// coverage: ql/formats job.header
    ///
    /// # Errors
    ///
    /// No flag at byte 6, or a name past the end.
    pub fn parse(b: &[u8]) -> Result<Self> {
        if be16(b, 6) != Some(FLAG) {
            return Err(Error::BadJob("no $4AFB flag at byte 6".into()));
        }
        let name = string_at(b, 8, "job name").map_err(|e| Error::BadJob(e.to_string()))?;
        Ok(Job { name })
    }
}

/// One SuperBASIC procedure or function a ROM defines.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Proc {
    /// Its name.
    pub name: String,
    /// The offset of its code in the image.
    pub entry: u32,
}

/// The header of a ROM image.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Rom {
    /// The offset of the procedure table, or 0.
    pub procs_at: u16,
    /// The offset of the initialisation code, or 0.
    pub init_at: u16,
    /// The ROM's name.
    pub name: String,
    /// The procedures of the table.
    pub procs: Vec<Proc>,
    /// The functions of the table.
    pub functions: Vec<Proc>,
}

impl Rom {
    /// Read a ROM header and its procedure tables.
    ///
    /// coverage: ql/formats rom.header rom.procs
    ///
    /// # Errors
    ///
    /// No `$4AFB0001` flag, or a name or table entry past the end.
    pub fn parse(b: &[u8]) -> Result<Self> {
        if be32(b, 0) != Some(ROM_FLAG) {
            return Err(Error::BadRom("no $4AFB0001 flag".into()));
        }
        let procs_at = be16(b, 4).unwrap_or(0);
        let init_at = be16(b, 6).unwrap_or(0);
        let name = string_at(b, 8, "ROM name")?;
        let (procs, functions) = if procs_at == 0 {
            (Vec::new(), Vec::new())
        } else {
            let mut at = usize::from(procs_at) + 2;
            let p = table(b, &mut at)?;
            at += 2;
            let f = table(b, &mut at)?;
            (p, f)
        };
        Ok(Rom {
            procs_at,
            init_at,
            name,
            procs,
            functions,
        })
    }
}

fn table(b: &[u8], at: &mut usize) -> Result<Vec<Proc>> {
    let mut out = Vec::new();
    loop {
        let off = be16(b, *at).ok_or_else(|| Error::BadRom(format!("table at {at} ends early")))?;
        if off == 0 {
            *at += 2;
            return Ok(out);
        }
        let entry = (*at as i64 + i64::from(off as i16)) as u32;
        let n = usize::from(
            *b.get(*at + 2)
                .ok_or_else(|| Error::BadRom(format!("name at {} past the end", *at + 2)))?,
        );
        let s = b
            .get(*at + 3..*at + 3 + n)
            .ok_or_else(|| Error::BadRom(format!("name at {} past the end", *at + 3)))?;
        if entry as usize >= b.len() {
            return Err(Error::BadRom(format!("{} points past the end", text(s))));
        }
        out.push(Proc {
            name: text(s),
            entry,
        });
        *at = (*at + 3 + n + 1) & !1;
    }
}

/// A user-supplied system ROM: the reset vectors and its size class.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct SystemRom {
    /// The initial supervisor stack pointer.
    pub ssp: u32,
    /// The reset program counter.
    pub pc: u32,
    /// The image length.
    pub len: usize,
}

/// The length of the QL's system ROM space.
pub const SYSTEM_ROM_LEN: usize = 0xc000;

impl SystemRom {
    /// coverage: ql/formats rom.system
    ///
    /// Read a 48 KiB system ROM (or one with a 16 KiB ROM slot image
    /// after it, 64 KiB).
    ///
    /// # Errors
    ///
    /// Another length, or a reset PC outside the ROM.
    pub fn parse(b: &[u8]) -> Result<Self> {
        if b.len() != SYSTEM_ROM_LEN && b.len() != 0x10000 {
            return Err(Error::BadSize {
                what: "QL system ROM (48 or 64 KiB)",
                len: b.len(),
            });
        }
        let ssp = be32(b, 0).unwrap_or(0);
        let pc = be32(b, 4).unwrap_or(0);
        if pc as usize >= b.len() {
            return Err(Error::BadRom(format!("reset PC {pc:#x} outside the ROM")));
        }
        Ok(SystemRom {
            ssp,
            pc,
            len: b.len(),
        })
    }
}
