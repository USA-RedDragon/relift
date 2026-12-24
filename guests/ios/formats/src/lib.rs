//! iOS and iPadOS app files for the iOS guest: an IPA or an extracted
//! `.app` directory ([`bundle`]), its `Info.plist`, and the Mach-O
//! platform and encryption checks ([`macho`]). relift reads only
//! decrypted apps and never decrypts one.

pub mod bundle;
pub mod macho;
pub mod manifest;

use std::fmt;

pub use plist::{Dictionary, Value};

/// Why an app could not be read.
#[derive(Debug)]
pub enum Error {
    /// A file could not be read.
    Io(String),
    /// The zip container is malformed.
    Zip(String),
    /// A zip entry names a path outside the archive.
    ZipSlip(String),
    /// A property list is malformed.
    Plist(String),
    /// No `Payload/<X>.app` was found.
    NoApp,
    /// More than one `Payload/<X>.app` was found.
    MultipleApps(Vec<String>),
    /// The app has no `Info.plist` or lacks a required key.
    Info(String),
    /// A Mach-O file is malformed.
    MachO { path: String, reason: String },
    /// A Mach-O file has no arm64 slice.
    NoArm64 { path: String },
    /// A Mach-O file names no platform.
    NoPlatform { path: String },
    /// The binary is built for the iOS simulator.
    Simulator { path: String },
    /// The binary is built for macOS, not iOS.
    MacOs { path: String },
    /// The binary is built for a platform other than iOS.
    UnsupportedPlatform { path: String, platform: u32 },
    /// The binary is encrypted; relift reads only decrypted apps and
    /// never decrypts.
    Encrypted { path: String },
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Io(m) => write!(f, "cannot read the app: {m}"),
            Error::Zip(m) => write!(f, "malformed zip: {m}"),
            Error::ZipSlip(n) => write!(f, "zip entry {n:?} escapes the archive"),
            Error::Plist(m) => write!(f, "malformed property list: {m}"),
            Error::NoApp => f.write_str("no Payload/<name>.app found"),
            Error::MultipleApps(a) => write!(f, "more than one app in Payload: {}", a.join(", ")),
            Error::Info(m) => write!(f, "Info.plist: {m}"),
            Error::MachO { path, reason } => write!(f, "{path}: malformed Mach-O: {reason}"),
            Error::NoArm64 { path } => write!(f, "{path}: no arm64 slice"),
            Error::NoPlatform { path } => write!(f, "{path}: names no platform"),
            Error::Simulator { path } => {
                write!(f, "{path}: built for the iOS simulator, not a device")
            }
            Error::MacOs { path } => write!(f, "{path}: built for macOS, not iOS"),
            Error::UnsupportedPlatform { path, platform } => {
                write!(f, "{path}: platform {platform} is not iOS")
            }
            Error::Encrypted { path } => write!(
                f,
                "{path}: encrypted; relift reads only decrypted apps and never decrypts"
            ),
        }
    }
}

impl std::error::Error for Error {}

/// Reads a binary or XML property list.
///
/// # Errors
///
/// The bytes are not a well-formed property list.
pub fn read_plist(bytes: &[u8]) -> Result<Value, Error> {
    Value::from_reader(std::io::Cursor::new(bytes)).map_err(|e| Error::Plist(e.to_string()))
}
