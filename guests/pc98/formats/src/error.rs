//! The error type of the crate: every parser returns it and none panics.

use std::fmt;

/// Result of this crate.
pub type Result<T> = std::result::Result<T, Error>;

/// Why some bytes are not a valid structure.
#[derive(Debug, Clone, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    /// The disk image failed to parse.
    Image(String),
    /// A read went past the end of the data.
    Truncated {
        /// What was being read.
        what: &'static str,
    },
    /// The boot sector has no usable BPB.
    BadBpb(&'static str),
    /// The partition table has no valid entry.
    NoPartition,
    /// A partition entry is outside the disk.
    BadPartition(&'static str),
    /// A cluster chain visits a cluster twice.
    ChainLoop {
        /// The cluster seen twice.
        cluster: u32,
    },
    /// A cluster chain names a cluster outside the data area.
    ChainOutOfRange {
        /// The cluster.
        cluster: u32,
    },
    /// A cluster chain runs into a free cluster.
    ChainFree {
        /// The cluster before the free one.
        cluster: u32,
    },
    /// A cluster chain runs into a bad cluster.
    ChainBad {
        /// The cluster before the bad one.
        cluster: u32,
    },
    /// A file's chain is shorter than its size.
    ChainShort {
        /// Bytes the entry declares.
        size: u32,
        /// Bytes the chain holds.
        chain: u64,
    },
    /// A path names no entry.
    NotFound(String),
    /// A path component is not an 8.3 name or goes through a file.
    BadPath(String),
    /// The entry is a directory, or not one.
    WrongKind {
        /// The path.
        path: String,
        /// Whether a directory was wanted.
        wanted_dir: bool,
    },
    /// Not an MZ executable.
    NotMz,
    /// A header field is inconsistent.
    BadHeader(&'static str),
    /// A COM file is empty or larger than a segment allows.
    BadCom,
    /// A font file is not of a known layout.
    BadFont(String),
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Image(e) => write!(f, "disk image: {e}"),
            Error::Truncated { what } => write!(f, "truncated while reading {what}"),
            Error::BadBpb(why) => write!(f, "no usable BPB: {why}"),
            Error::NoPartition => write!(f, "no valid partition entry"),
            Error::BadPartition(why) => write!(f, "bad partition entry: {why}"),
            Error::ChainLoop { cluster } => write!(f, "cluster chain loops at cluster {cluster}"),
            Error::ChainOutOfRange { cluster } => {
                write!(f, "cluster chain leaves the volume at cluster {cluster}")
            }
            Error::ChainFree { cluster } => {
                write!(f, "cluster chain runs into a free cluster after {cluster}")
            }
            Error::ChainBad { cluster } => {
                write!(f, "cluster chain runs into a bad cluster after {cluster}")
            }
            Error::ChainShort { size, chain } => {
                write!(f, "file of {size} bytes has a chain of {chain} bytes")
            }
            Error::NotFound(p) => write!(f, "{p}: not found"),
            Error::BadPath(p) => write!(f, "{p}: not a valid 8.3 path"),
            Error::WrongKind { path, wanted_dir } => {
                if *wanted_dir {
                    write!(f, "{path}: not a directory")
                } else {
                    write!(f, "{path}: is a directory")
                }
            }
            Error::NotMz => write!(f, "not an MZ executable"),
            Error::BadHeader(why) => write!(f, "bad header: {why}"),
            Error::BadCom => write!(f, "a COM file is 1 to 65280 bytes"),
            Error::BadFont(why) => write!(f, "not a known font layout: {why}"),
        }
    }
}

impl std::error::Error for Error {}

impl From<relift_diskimg::ImageError> for Error {
    fn from(e: relift_diskimg::ImageError) -> Self {
        Error::Image(e.to_string())
    }
}
