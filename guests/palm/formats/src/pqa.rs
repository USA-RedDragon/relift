//! The launch header of a web clipping (`.pqa`): the app info block of a
//! record database of type `pqa ` and creator `clpr`. It holds the `lnch`
//! signature, the header and encoding versions, then four length-prefixed
//! fields, each a count of 16-bit words followed by that many words: the
//! version string, the title, the large icon and the small icon (Palm
//! bitmaps without colour tables, decoded by [`PqaHeader::icons`]). The records hold the encoded web content,
//! which this crate does not decode.

use crate::bitmap::Family;
use crate::error::{Error, Result};
use crate::header::{be16, latin1};

/// The signature at the start of the block.
pub const SIGNATURE: [u8; 4] = *b"lnch";

/// The launch header.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct PqaHeader {
    /// The version of the header.
    pub header_version: u16,
    /// The version of the content encoding of every record.
    pub encoding_version: u16,
    /// The version string, as stored (NUL-terminated, word-padded).
    pub version: Vec<u8>,
    /// The title, as stored (NUL-terminated, word-padded).
    pub title: Vec<u8>,
    /// The large icon bitmap.
    pub icon: Vec<u8>,
    /// The small icon bitmap.
    pub small_icon: Vec<u8>,
}

fn field<'a>(b: &'a [u8], at: &mut usize, name: &'static str) -> Result<&'a [u8]> {
    if *at + 2 > b.len() {
        return Err(Error::PqaTruncated(name));
    }
    let n = usize::from(be16(b, *at)) * 2;
    *at += 2;
    if *at + n > b.len() {
        return Err(Error::PqaTruncated(name));
    }
    let v = &b[*at..*at + n];
    *at += n;
    Ok(v)
}

fn pad(v: &[u8]) -> Vec<u8> {
    let mut v = v.to_vec();
    if !v.len().is_multiple_of(2) {
        v.push(0);
    }
    v
}

impl PqaHeader {
    /// Read the header at the start of an app info block; the rest follows it.
    ///
    /// coverage: palm/formats pqa.signature pqa.hdr-version pqa.enc-version pqa.version-string pqa.title
    ///
    /// # Errors
    ///
    /// No `lnch` signature, or the block ends inside a field.
    pub fn parse(app_info: &[u8]) -> Result<(PqaHeader, &[u8])> {
        if app_info.len() < 4 || app_info[..4] != SIGNATURE {
            return Err(Error::NotPqa);
        }
        if app_info.len() < 8 {
            return Err(Error::PqaTruncated("hdrVersion"));
        }
        let mut at = 8;
        let version = field(app_info, &mut at, "verStr")?.to_vec();
        let title = field(app_info, &mut at, "pqaTitleStr")?.to_vec();
        let icon = field(app_info, &mut at, "icon")?.to_vec();
        let small_icon = field(app_info, &mut at, "smIcon")?.to_vec();
        Ok((
            PqaHeader {
                header_version: be16(app_info, 4),
                encoding_version: be16(app_info, 6),
                version,
                title,
                icon,
                small_icon,
            },
            &app_info[at..],
        ))
    }

    /// A header with text fields `version` and `title` (NUL-terminated and
    /// padded to a word) and the given icons (padded to a word).
    #[must_use]
    pub fn new(version: &str, title: &str, icon: &[u8], small_icon: &[u8]) -> PqaHeader {
        let text = |s: &str| {
            let mut v: Vec<u8> = s.bytes().collect();
            v.push(0);
            pad(&v)
        };
        PqaHeader {
            header_version: 1,
            encoding_version: 0,
            version: text(version),
            title: text(title),
            icon: pad(icon),
            small_icon: pad(small_icon),
        }
    }

    /// The version string, decoded from Latin-1.
    #[must_use]
    pub fn version_text(&self) -> String {
        latin1(&self.version)
    }

    /// The title, decoded from Latin-1.
    #[must_use]
    pub fn title_text(&self) -> String {
        latin1(&self.title)
    }

    /// The large and small icons decoded as bitmap families; an empty
    /// field gives `None`.
    ///
    /// coverage: palm/formats pqa.icon pqa.small-icon
    ///
    /// # Errors
    ///
    /// An icon is not a well-formed bitmap family.
    pub fn icons(&self) -> Result<(Option<Family>, Option<Family>)> {
        let one = |b: &[u8]| (!b.is_empty()).then(|| Family::parse(b)).transpose();
        Ok((one(&self.icon)?, one(&self.small_icon)?))
    }

    /// The bytes of the header; every field is padded to a whole word.
    #[must_use]
    pub fn to_bytes(&self) -> Vec<u8> {
        let mut out = SIGNATURE.to_vec();
        out.extend_from_slice(&self.header_version.to_be_bytes());
        out.extend_from_slice(&self.encoding_version.to_be_bytes());
        for f in [&self.version, &self.title, &self.icon, &self.small_icon] {
            let f = pad(f);
            out.extend_from_slice(&u16::try_from(f.len() / 2).unwrap_or(u16::MAX).to_be_bytes());
            out.extend_from_slice(&f);
        }
        out
    }
}
