//! ROM image checks by size and reset vector only. relift never embeds,
//! ships or recognizes Apple ROM contents; the user supplies them.

/// An Apple II machine model.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub enum Model {
    /// Apple ][.
    Ii,
    /// Apple ][ plus.
    IiPlus,
    /// Apple //e.
    Iie,
    /// Apple //e enhanced.
    IieEnhanced,
    /// Apple //c.
    Iic,
}

impl Model {
    /// The name used on command lines and in output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Model::Ii => "ii",
            Model::IiPlus => "iiplus",
            Model::Iie => "iie",
            Model::IieEnhanced => "iie-enh",
            Model::Iic => "iic",
        }
    }
}

/// What kind of ROM a file is.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum RomKind {
    /// 12 KiB for `$D000-$FFFF`: the ][ and ][ plus.
    Main12k,
    /// 16 KiB for `$C000-$FFFF`: the //e and //c.
    Main16k,
    /// 32 KiB: two 16 KiB banks of a //c.
    Main32k,
    /// 256 bytes: a Disk II controller PROM.
    DiskII,
    /// 2 KiB character generator.
    Char2k,
    /// 4 KiB character generator.
    Char4k,
}

impl RomKind {
    /// The name used in output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            RomKind::Main12k => "main-12k",
            RomKind::Main16k => "main-16k",
            RomKind::Main32k => "main-32k",
            RomKind::DiskII => "diskii-prom",
            RomKind::Char2k => "char-2k",
            RomKind::Char4k => "char-4k",
        }
    }
}

/// The result of checking a ROM file.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct RomInfo {
    /// The file size.
    pub len: usize,
    /// The kind by size.
    pub kind: RomKind,
    /// The reset vector, for main ROMs.
    pub reset: Option<u16>,
    /// Whether the reset vector points into the ROM's own range.
    pub reset_ok: Option<bool>,
    /// The models the ROM can serve by size and structure.
    pub models: Vec<Model>,
    /// What was checked.
    pub reasons: Vec<String>,
}

fn vector(rom: &[u8], at: usize) -> u16 {
    u16::from_le_bytes([rom[at], rom[at + 1]])
}

/// Classify a ROM file.
///
/// # Errors
///
/// The size is none of the known ROM sizes.
pub fn check(rom: &[u8]) -> Result<RomInfo, crate::Error> {
    let len = rom.len();
    let (kind, base, models): (RomKind, Option<u16>, Vec<Model>) = match len {
        12288 => (
            RomKind::Main12k,
            Some(0xD000),
            vec![Model::Ii, Model::IiPlus],
        ),
        16384 => (
            RomKind::Main16k,
            Some(0xC000),
            vec![Model::Iie, Model::IieEnhanced, Model::Iic],
        ),
        32768 => (RomKind::Main32k, Some(0xC000), vec![Model::Iic]),
        256 => (RomKind::DiskII, None, vec![]),
        2048 => (RomKind::Char2k, None, vec![Model::Ii, Model::IiPlus]),
        4096 => (
            RomKind::Char4k,
            None,
            vec![Model::Iie, Model::IieEnhanced, Model::Iic],
        ),
        n => return Err(crate::Error::UnknownFormat(n)),
    };
    let mut reasons = vec![format!("{len} bytes is a {} image", kind.name())];
    let (mut reset, mut reset_ok) = (None, None);
    if let Some(base) = base {
        let top = if len == 32768 { &rom[16384..] } else { rom };
        let v = vector(top, top.len() - 4);
        let ok = v >= base;
        reasons.push(format!(
            "reset vector ${v:04X} is {} ${base:04X}-$FFFF",
            if ok { "inside" } else { "outside" }
        ));
        if len == 32768 {
            let lo = vector(&rom[..16384], 16380);
            reasons.push(format!("bank 0 reset vector ${lo:04X}"));
        }
        reset = Some(v);
        reset_ok = Some(ok);
    }
    let models = if reset_ok == Some(false) {
        Vec::new()
    } else {
        models
    };
    Ok(RomInfo {
        len,
        kind,
        reset,
        reset_ok,
        models,
        reasons,
    })
}
