//! The cartridge header the executive reads at address 0.

use crate::error::{Error, Result};

/// The bytes every header starts with.
pub const MAGIC: &[u8; 5] = b"g GCE";

/// The string terminator.
pub const END: u8 = 0x80;

/// The longest copyright string accepted before its terminator.
const MAX_COPYRIGHT: usize = 32;

/// The most title lines accepted before the 0 byte.
const MAX_LINES: usize = 16;

/// The longest title line text accepted before its terminator.
const MAX_TEXT: usize = 64;

/// One title line: the text and where and how large the executive draws it.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct TitleLine {
    /// Character height (signed, the executive's text size byte).
    pub height: i8,
    /// Character width.
    pub width: u8,
    /// Position, relative Y.
    pub y: i8,
    /// Position, relative X.
    pub x: i8,
    /// The text bytes, without the terminator.
    pub text: Vec<u8>,
}

impl TitleLine {
    /// The text with every byte outside printable ASCII shown as `?`.
    pub fn text_lossy(&self) -> String {
        self.text
            .iter()
            .map(|&b| {
                if (0x20..0x7f).contains(&b) {
                    char::from(b)
                } else {
                    '?'
                }
            })
            .collect()
    }
}

/// A decoded header.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Header {
    /// The copyright string, without the terminator (starts with `g GCE`).
    pub copyright: Vec<u8>,
    /// The four digits after `g GCE `, when present.
    pub year: Option<u16>,
    /// Address of the title music.
    pub music: u16,
    /// The title lines, in order.
    pub lines: Vec<TitleLine>,
    /// Address of the first byte after the header: where the executive
    /// enters the cartridge's code.
    pub code_start: u16,
}

fn take<'a>(b: &'a [u8], at: usize, n: usize, what: &'static str) -> Result<&'a [u8]> {
    b.get(at..at + n).ok_or(Error::Truncated(what))
}

fn until_end(b: &[u8], at: usize, max: usize, what: &'static str) -> Result<Vec<u8>> {
    let rest = b.get(at..).ok_or(Error::Truncated(what))?;
    match rest.iter().take(max + 1).position(|&c| c == END) {
        Some(n) if n <= max => Ok(rest[..n].to_vec()),
        Some(_) => Err(Error::Unsupported(format!(
            "{what} longer than {max} bytes"
        ))),
        None if rest.len() <= max => Err(Error::Truncated(what)),
        None => Err(Error::Unsupported(format!(
            "{what} longer than {max} bytes"
        ))),
    }
}

impl Header {
    /// Whether `bytes` start with the copyright magic.
    pub fn is_present(bytes: &[u8]) -> bool {
        bytes.starts_with(MAGIC)
    }

    /// Decode the header at the start of `bytes`.
    ///
    /// # Errors
    ///
    /// The magic is missing, the image ends inside the header, or a string
    /// or the line list is longer than any the executive draws.
    pub fn parse(bytes: &[u8]) -> Result<Header> {
        if bytes.is_empty() {
            return Err(Error::Empty);
        }
        if !Header::is_present(bytes) {
            return Err(Error::Unsupported("no \"g GCE\" copyright header".into()));
        }
        let copyright = until_end(bytes, 0, MAX_COPYRIGHT, "copyright string")?;
        let year = copyright
            .get(6..10)
            .filter(|d| copyright.get(5) == Some(&b' ') && d.iter().all(u8::is_ascii_digit))
            .and_then(|d| std::str::from_utf8(d).ok())
            .and_then(|s| s.parse().ok());
        let mut at = copyright.len() + 1;
        let m = take(bytes, at, 2, "music pointer")?;
        let music = u16::from_be_bytes([m[0], m[1]]);
        at += 2;
        let mut lines = Vec::new();
        loop {
            let first = *take(bytes, at, 1, "title lines")?.first().unwrap_or(&0);
            if first == 0 {
                at += 1;
                break;
            }
            if lines.len() == MAX_LINES {
                return Err(Error::Unsupported(format!(
                    "more than {MAX_LINES} title lines"
                )));
            }
            let f = take(bytes, at, 4, "title line")?;
            let text = until_end(bytes, at + 4, MAX_TEXT, "title line")?;
            at += 4 + text.len() + 1;
            lines.push(TitleLine {
                height: f[0] as i8,
                width: f[1],
                y: f[2] as i8,
                x: f[3] as i8,
                text,
            });
        }
        let code_start = u16::try_from(at)
            .map_err(|_| Error::Unsupported("header longer than the address space".into()))?;
        Ok(Header {
            copyright,
            year,
            music,
            lines,
            code_start,
        })
    }
}
