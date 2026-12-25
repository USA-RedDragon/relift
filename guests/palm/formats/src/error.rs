//! The one error type of the database reader.

use std::fmt;

use crate::db::Region;

/// A failure to read a database or one of its blocks.
#[derive(Clone, Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The file is shorter than the 78-byte header.
    TooShort(usize),
    /// The 32-byte name field holds no NUL terminator.
    NameNotTerminated,
    /// `nextRecordListID` is not 0: a file holds one list only.
    NextRecordList(u32),
    /// The record or resource list runs past the end of the file.
    ListTruncated {
        /// Entries in the list.
        count: u16,
        /// Bytes the header and list need.
        need: usize,
        /// Bytes in the file.
        len: usize,
    },
    /// A block starts inside the header or the list.
    InHeader {
        /// The block.
        region: Region,
        /// Its offset.
        offset: u32,
    },
    /// A block starts past the end of the file.
    OutOfRange {
        /// The block.
        region: Region,
        /// Its offset.
        offset: u32,
        /// Bytes in the file.
        len: usize,
    },
    /// A block starts before the block in front of it.
    Overlap {
        /// The block.
        region: Region,
        /// Its offset.
        offset: u32,
        /// The start of the block in front of it.
        previous: u32,
    },
    /// The app info block is shorter than the 276-byte category block.
    CategoryTooShort(usize),
    /// The app info block of a web clipping does not start with `lnch`.
    NotPqa,
    /// The web clipping launch header ends inside the named field.
    PqaTruncated(&'static str),
    /// A resource ends inside the named field.
    Truncated {
        /// The resource, as `type id`.
        resource: &'static str,
        /// The field.
        field: &'static str,
    },
    /// The `code 0` jump table size is not a multiple of 8 or overruns the resource.
    JumpTable {
        /// The size field.
        size: u32,
        /// Bytes after the 16-byte header.
        have: usize,
    },
    /// A `data 0` stream holds a byte that starts no run.
    BadRun {
        /// The offset of the byte in the resource.
        offset: usize,
        /// The byte.
        byte: u8,
    },
    /// An initialised data block falls outside the A5 world.
    OutsideA5 {
        /// The block's A5 offset.
        a5_offset: i32,
        /// Its length.
        len: usize,
    },
    /// A bitmap ends inside the named part.
    BitmapTruncated(&'static str),
    /// A bitmap header version above 3.
    BitmapVersion(u8),
    /// A `pixelSize` other than 1, 2, 4, 8 or 16 (0 in version 0).
    PixelSize(u8),
    /// A version 3 density other than 72, 108, 144, 216 or 288.
    Density(u16),
    /// An unknown or unsupported `pixelFormat`.
    PixelFormat(u8),
    /// `rowBytes` holds fewer bits than a row of pixels.
    RowBytes {
        /// The `rowBytes` field.
        row_bytes: u16,
        /// The width.
        width: u16,
        /// Bits per pixel.
        depth: u8,
    },
    /// The bits or colour table are stored as a pointer, which a resource
    /// cannot hold.
    Indirect(&'static str),
    /// An unknown `compressionType`.
    CompressionType(u8),
    /// A compressed run writes past the end of its row.
    Overrun {
        /// The compression.
        compression: &'static str,
        /// The row.
        row: usize,
    },
    /// The compressed stream ends inside a row.
    Underrun {
        /// The compression.
        compression: &'static str,
        /// The row.
        row: usize,
    },
    /// An RLE run with count 0.
    ZeroRun {
        /// The row.
        row: usize,
    },
    /// A bitmap family's chain points past the resource.
    ChainOutOfRange {
        /// The offset of the missing member.
        offset: usize,
    },
    /// A bitmap or font cannot be built as asked.
    Unsupported(&'static str),
    /// A font ends inside the named part.
    FontTruncated(&'static str),
    /// `lastChar` is below `firstChar`.
    FontChars {
        /// `firstChar`.
        first: i16,
        /// `lastChar`.
        last: i16,
    },
    /// The named font table does not fit between the header and `owTLoc`.
    FontTables(&'static str),
}

/// The result type of the database reader.
pub type Result<T> = std::result::Result<T, Error>;

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::TooShort(n) => {
                write!(f, "malformed: {n} bytes is shorter than the 78-byte header")
            }
            Error::NameNotTerminated => {
                write!(f, "malformed: the database name has no NUL terminator")
            }
            Error::NextRecordList(v) => write!(f, "malformed: nextRecordListID is {v:#x}, not 0"),
            Error::ListTruncated { count, need, len } => write!(
                f,
                "malformed: a list of {count} entries needs {need} bytes, the file has {len}"
            ),
            Error::InHeader { region, offset } => {
                write!(
                    f,
                    "malformed: {region} at {offset:#x} starts inside the header or list"
                )
            }
            Error::OutOfRange {
                region,
                offset,
                len,
            } => {
                write!(
                    f,
                    "malformed: {region} at {offset:#x} is past the end ({len} bytes)"
                )
            }
            Error::Overlap {
                region,
                offset,
                previous,
            } => write!(
                f,
                "malformed: {region} at {offset:#x} starts before the block at {previous:#x}"
            ),
            Error::CategoryTooShort(n) => {
                write!(
                    f,
                    "malformed: an app info block of {n} bytes holds no category block"
                )
            }
            Error::NotPqa => write!(
                f,
                "malformed: the web clipping app info does not start with 'lnch'"
            ),
            Error::PqaTruncated(field) => {
                write!(f, "malformed: the web clipping header ends in {field}")
            }
            Error::Truncated { resource, field } => {
                write!(f, "malformed: {resource} ends in {field}")
            }
            Error::JumpTable { size, have } => write!(
                f,
                "malformed: code 0 jump table of {size} bytes, {have} bytes follow the header"
            ),
            Error::BadRun { offset, byte } => {
                write!(
                    f,
                    "malformed: data 0 byte {byte:#04x} at {offset:#x} starts no run"
                )
            }
            Error::OutsideA5 { a5_offset, len } => write!(
                f,
                "malformed: data 0 block of {len} bytes at A5{a5_offset:+} is outside the A5 world"
            ),
            Error::BitmapTruncated(part) => write!(f, "malformed: the bitmap ends in {part}"),
            Error::BitmapVersion(v) => write!(f, "malformed: bitmap version {v}"),
            Error::PixelSize(v) => write!(f, "malformed: bitmap pixel size {v}"),
            Error::Density(v) => write!(f, "malformed: bitmap density {v}"),
            Error::PixelFormat(v) => write!(f, "unsupported: bitmap pixel format {v}"),
            Error::RowBytes {
                row_bytes,
                width,
                depth,
            } => write!(
                f,
                "malformed: {row_bytes} bytes per row cannot hold {width} pixels of {depth} bits"
            ),
            Error::Indirect(part) => write!(f, "malformed: the bitmap's {part} is a pointer"),
            Error::CompressionType(v) => write!(f, "malformed: bitmap compression type {v:#04x}"),
            Error::Overrun { compression, row } => {
                write!(f, "malformed: {compression} run overruns row {row}")
            }
            Error::Underrun { compression, row } => {
                write!(f, "malformed: {compression} data ends in row {row}")
            }
            Error::ZeroRun { row } => write!(f, "malformed: RLE run of 0 bytes in row {row}"),
            Error::ChainOutOfRange { offset } => write!(
                f,
                "malformed: the bitmap family member at {offset:#x} is past the end"
            ),
            Error::Unsupported(what) => write!(f, "unsupported: {what}"),
            Error::FontTruncated(part) => write!(f, "malformed: the font ends in {part}"),
            Error::FontChars { first, last } => {
                write!(
                    f,
                    "malformed: font lastChar {last} is below firstChar {first}"
                )
            }
            Error::FontTables(part) => {
                write!(f, "malformed: the font's {part} does not fit its owTLoc")
            }
        }
    }
}

impl std::error::Error for Error {}
