//! Famicom Disk System images: fwNES `.fds` (with or without its 16-byte
//! header) and `.qd` (sides of 65,536 bytes with a 2-byte CRC after each
//! block). The CRCs of a QD image are skipped, not checked.

use crate::error::{Error, Result};
use crate::slice::Slice;

/// The length of the fwNES header.
pub const HEADER_LEN: usize = 16;
/// The magic of the fwNES header.
pub const MAGIC: &[u8; 4] = b"FDS\x1A";
/// The bytes of one side of an FDS image.
pub const FDS_SIDE: usize = 65_500;
/// The bytes of one side of a QD image.
pub const QD_SIDE: usize = 65_536;
/// The verification string of the disk info block.
pub const VERIFY: &[u8; 14] = b"*NINTENDO-HVC*";

const INFO_LEN: usize = 56;
const COUNT_LEN: usize = 2;
const FILE_HEADER_LEN: usize = 16;

/// The container the image uses.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Container {
    /// fwNES with its 16-byte header.
    FdsHeader,
    /// Sides of 65,500 bytes with no header.
    FdsHeaderless,
    /// Sides of 65,536 bytes with block CRCs.
    Qd,
}

impl Container {
    /// A short name for tool output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Container::FdsHeader => "fds",
            Container::FdsHeaderless => "fds headerless",
            Container::Qd => "qd",
        }
    }

    fn crc_len(self) -> usize {
        if self == Container::Qd { 2 } else { 0 }
    }

    fn side_len(self) -> usize {
        if self == Container::Qd {
            QD_SIDE
        } else {
            FDS_SIDE
        }
    }
}

/// What a file's data is for.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FileKind {
    /// Program, loaded into PRG RAM.
    Prg,
    /// Character data, loaded into CHR RAM.
    Chr,
    /// Nametable data, loaded into VRAM.
    Nametable,
    /// A kind byte the format does not define.
    Other(u8),
}

impl FileKind {
    /// A short name for tool output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            FileKind::Prg => "prg",
            FileKind::Chr => "chr",
            FileKind::Nametable => "nametable",
            FileKind::Other(_) => "other",
        }
    }
}

/// The disk info block (block 1).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct DiskInfo {
    /// The `*NINTENDO-HVC*` string is present.
    pub verified: bool,
    /// The licensee code.
    pub manufacturer: u8,
    /// The three-letter game name.
    pub game_name: String,
    /// The game type byte.
    pub game_type: u8,
    /// The game revision.
    pub revision: u8,
    /// The side number.
    pub side_number: u8,
    /// The disk number.
    pub disk_number: u8,
    /// The file id loaded at boot: every file with an id up to it loads.
    pub boot_file: u8,
    /// The manufacturing date, three BCD bytes.
    pub manufacturing_date: [u8; 3],
    /// The country code.
    pub country: u8,
    /// The rewrite date, three BCD bytes.
    pub rewrite_date: [u8; 3],
    /// The rewrite count, BCD.
    pub rewrite_count: u8,
}

/// One file of a side: its header block and its data block.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct File {
    /// The file number.
    pub number: u8,
    /// The file id the disk API asks for.
    pub id: u8,
    /// The name, trimmed of trailing spaces and zero bytes.
    pub name: String,
    /// The address the file loads at.
    pub load_addr: u16,
    /// The size in bytes the header declares.
    pub size: u16,
    /// What the file is.
    pub kind: FileKind,
    /// The data in the image.
    pub data: Slice,
    /// The file lies beyond the count in block 2 (a hidden file).
    pub hidden: bool,
    /// Offset of the file header block.
    pub offset: usize,
}

/// A malformed block, with its offset in the image.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Problem {
    /// Offset in the image.
    pub offset: usize,
    /// What is wrong.
    pub reason: String,
}

/// One disk side.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Side {
    /// Offset of the side in the image.
    pub offset: usize,
    /// The disk info block, when it could be read.
    pub info: Option<DiskInfo>,
    /// The file count of block 2, when it could be read.
    pub file_count: Option<u8>,
    /// The files, in disk order.
    pub files: Vec<File>,
    /// The malformed blocks.
    pub problems: Vec<Problem>,
}

/// A parsed FDS or QD image.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Fds {
    /// The container.
    pub container: Container,
    /// The sides.
    pub sides: Vec<Side>,
}

fn trim_name(bytes: &[u8]) -> String {
    let s = String::from_utf8_lossy(bytes);
    s.trim_end_matches(['\0', ' ']).to_owned()
}

impl Fds {
    /// Whether `image` starts with the fwNES header.
    #[must_use]
    pub fn present(image: &[u8]) -> bool {
        image.len() >= MAGIC.len() && &image[..MAGIC.len()] == MAGIC
    }

    /// Whether the size alone fits a headerless FDS or a QD image.
    #[must_use]
    pub fn size_fits(len: usize) -> Option<Container> {
        if len == 0 {
            None
        } else if len.is_multiple_of(QD_SIDE) {
            Some(Container::Qd)
        } else if len.is_multiple_of(FDS_SIDE) {
            Some(Container::FdsHeaderless)
        } else {
            None
        }
    }

    /// Parse an image, picking the container from the header or the size.
    ///
    /// # Errors
    ///
    /// The image is empty, has a short header, declares more sides than it
    /// holds, or its size fits no layout. A malformed block inside a side is
    /// not an error: it is listed in [`Side::problems`].
    pub fn parse(image: &[u8]) -> Result<Fds> {
        if image.is_empty() {
            return Err(Error::Empty);
        }
        let (container, base, sides) = if Fds::present(image) {
            if image.len() < HEADER_LEN {
                return Err(Error::TooShort {
                    what: "an FDS header",
                    len: image.len(),
                });
            }
            let sides = usize::from(image[4]);
            let present = image.len() - HEADER_LEN;
            let declared = sides * FDS_SIDE;
            if sides == 0 || declared > present {
                return Err(Error::Truncated {
                    declared: declared as u64,
                    present: present as u64,
                });
            }
            (Container::FdsHeader, HEADER_LEN, sides)
        } else {
            let c = Fds::size_fits(image.len()).ok_or(Error::BadDiskSize(image.len()))?;
            (c, 0, image.len() / c.side_len())
        };
        let side_len = container.side_len();
        let sides = (0..sides)
            .map(|i| {
                let offset = base + i * side_len;
                parse_side(image, offset, side_len, container)
            })
            .collect();
        Ok(Fds { container, sides })
    }

    /// The number of files over all sides.
    #[must_use]
    pub fn file_count(&self) -> usize {
        self.sides.iter().map(|s| s.files.len()).sum()
    }

    /// The number of malformed blocks over all sides.
    #[must_use]
    pub fn problem_count(&self) -> usize {
        self.sides.iter().map(|s| s.problems.len()).sum()
    }
}

fn parse_side(image: &[u8], offset: usize, side_len: usize, container: Container) -> Side {
    let end = offset + side_len;
    let crc = container.crc_len();
    let mut side = Side {
        offset,
        info: None,
        file_count: None,
        files: Vec::new(),
        problems: Vec::new(),
    };
    let mut at = offset;
    let problem = |side: &mut Side, at: usize, reason: &str| {
        side.problems.push(Problem {
            offset: at,
            reason: reason.to_owned(),
        });
    };
    if end - at < INFO_LEN + crc || image[at] != 1 {
        problem(&mut side, at, "the disk info block (1) is missing");
        return side;
    }
    let b = &image[at..at + INFO_LEN];
    let verified = &b[1..15] == VERIFY;
    if !verified {
        problem(&mut side, at, "the *NINTENDO-HVC* string is missing");
    }
    side.info = Some(DiskInfo {
        verified,
        manufacturer: b[0x0F],
        game_name: trim_name(&b[0x10..0x13]),
        game_type: b[0x13],
        revision: b[0x14],
        side_number: b[0x15],
        disk_number: b[0x16],
        boot_file: b[0x19],
        manufacturing_date: [b[0x1F], b[0x20], b[0x21]],
        country: b[0x22],
        rewrite_date: [b[0x2C], b[0x2D], b[0x2E]],
        rewrite_count: b[0x34],
    });
    at += INFO_LEN + crc;
    if end - at < COUNT_LEN + crc || image[at] != 2 {
        problem(&mut side, at, "the file count block (2) is missing");
        return side;
    }
    let count = image[at + 1];
    side.file_count = Some(count);
    at += COUNT_LEN + crc;
    loop {
        if at >= end || image[at..end].iter().all(|&x| x == 0) {
            break;
        }
        let code = image[at];
        if code != 3 {
            problem(
                &mut side,
                at,
                &format!("expected a file header block (3), found block code {code}"),
            );
            break;
        }
        if end - at < FILE_HEADER_LEN + crc {
            problem(&mut side, at, "the file header block (3) is cut off");
            break;
        }
        let h = &image[at..at + FILE_HEADER_LEN];
        let size = u16::from_le_bytes([h[0x0D], h[0x0E]]);
        let header_at = at;
        at += FILE_HEADER_LEN + crc;
        if at >= end || image[at] != 4 {
            problem(
                &mut side,
                at.min(end),
                "the file data block (4) is missing after its header",
            );
            break;
        }
        let data_at = at + 1;
        let used = usize::from(size);
        if data_at + used + crc > end {
            problem(&mut side, at, "the file data block (4) runs past the side");
            break;
        }
        let kind = match h[0x0F] {
            0 => FileKind::Prg,
            1 => FileKind::Chr,
            2 => FileKind::Nametable,
            n => FileKind::Other(n),
        };
        side.files.push(File {
            number: h[1],
            id: h[2],
            name: trim_name(&h[3..11]),
            load_addr: u16::from_le_bytes([h[0x0B], h[0x0C]]),
            size,
            kind,
            data: Slice {
                offset: data_at,
                len: used,
            },
            hidden: side.files.len() >= usize::from(count),
            offset: header_at,
        });
        at = data_at + used + crc;
    }
    side
}
