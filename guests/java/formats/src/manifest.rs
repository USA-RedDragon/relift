//! Attribute files: the JAR manifest (`META-INF/MANIFEST.MF`) of the JAR
//! File Specification and the MIDP application descriptor (JAD).
//!
//! A manifest is a main section and named sections, separated by blank
//! lines. A header is `Name: value`; a line that starts with one space
//! continues the line before it (writers wrap at 72 bytes). A JAD is one
//! flat list of `Name: value` lines with the value's leading and trailing
//! spaces and tabs removed, and no continuation lines.

use std::fmt;

/// Why an attribute file was refused.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum AttrError {
    /// A line has no `:` after the attribute name.
    NoColon {
        /// The 1-based line number.
        line: usize,
    },
    /// An attribute name is empty or holds a byte the grammar does not
    /// allow (letters, digits, `-` and `_`).
    BadName {
        /// The 1-based line number.
        line: usize,
        /// The name as written.
        name: String,
    },
    /// A continuation line comes before any header of its section.
    StrayContinuation {
        /// The 1-based line number.
        line: usize,
    },
    /// One section names the same attribute twice.
    Duplicate {
        /// The 1-based line number of the second one.
        line: usize,
        /// The attribute's name.
        name: String,
    },
    /// A named section of a manifest does not start with `Name:`.
    SectionWithoutName {
        /// The 1-based line number of the section's first header.
        line: usize,
    },
}

impl fmt::Display for AttrError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::NoColon { line } => write!(f, "line {line}: no ':' after the attribute name"),
            Self::BadName { line, name } => {
                write!(f, "line {line}: {name:?} is not a valid attribute name")
            }
            Self::StrayContinuation { line } => {
                write!(f, "line {line}: continuation line with no header before it")
            }
            Self::Duplicate { line, name } => {
                write!(
                    f,
                    "line {line}: attribute {name:?} appears twice in its section"
                )
            }
            Self::SectionWithoutName { line } => {
                write!(f, "line {line}: a named section must start with Name:")
            }
        }
    }
}

impl std::error::Error for AttrError {}

/// One attribute section: headers in file order, looked up by name without
/// regard to ASCII case.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Section {
    attrs: Vec<(String, String)>,
}

impl Section {
    /// The value of the attribute named `name` (ASCII case-insensitive).
    #[must_use]
    pub fn get(&self, name: &str) -> Option<&str> {
        self.attrs
            .iter()
            .find(|(k, _)| k.eq_ignore_ascii_case(name))
            .map(|(_, v)| v.as_str())
    }

    /// Every attribute in file order.
    #[must_use]
    pub fn attrs(&self) -> &[(String, String)] {
        &self.attrs
    }

    /// Whether the section has no attributes.
    #[must_use]
    pub fn is_empty(&self) -> bool {
        self.attrs.is_empty()
    }

    pub(crate) fn insert(&mut self, name: String, value: String) {
        self.attrs.push((name, value));
    }

    fn push(&mut self, line: usize, name: String, value: String) -> Result<(), AttrError> {
        if self.get(&name).is_some() {
            return Err(AttrError::Duplicate { line, name });
        }
        self.attrs.push((name, value));
        Ok(())
    }
}

/// A parsed JAR manifest.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Manifest {
    /// The main section.
    pub main: Section,
    /// The named sections, each with its `Name` value.
    pub sections: Vec<(String, Section)>,
}

/// Decodes attribute-file bytes: UTF-8, and ISO-8859-1 when the bytes are
/// not UTF-8 (old phone tools wrote Latin-1 descriptors). A leading UTF-8
/// byte order mark is dropped.
#[must_use]
pub fn decode_text(bytes: &[u8]) -> String {
    let bytes = bytes.strip_prefix(b"\xef\xbb\xbf").unwrap_or(bytes);
    match std::str::from_utf8(bytes) {
        Ok(s) => s.to_owned(),
        Err(_) => bytes.iter().map(|&b| char::from(b)).collect(),
    }
}

fn lines(text: &str) -> Vec<&str> {
    let mut out = Vec::new();
    let mut rest = text;
    while !rest.is_empty() {
        match rest.find(['\r', '\n']) {
            Some(i) => {
                out.push(&rest[..i]);
                let skip = if rest[i..].starts_with("\r\n") { 2 } else { 1 };
                rest = &rest[i + skip..];
            }
            None => {
                out.push(rest);
                rest = "";
            }
        }
    }
    out
}

fn valid_name(name: &str) -> bool {
    !name.is_empty()
        && name
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || b == b'-' || b == b'_')
}

fn split_header(line_no: usize, line: &str) -> Result<(String, &str), AttrError> {
    let colon = line.find(':').ok_or(AttrError::NoColon { line: line_no })?;
    let name = &line[..colon];
    if !valid_name(name) {
        return Err(AttrError::BadName {
            line: line_no,
            name: name.to_owned(),
        });
    }
    Ok((name.to_owned(), &line[colon + 1..]))
}

impl Manifest {
    /// Parses manifest bytes.
    ///
    /// # Errors
    ///
    /// A header line has no colon or a bad name, a continuation line has
    /// no header before it, a section repeats an attribute, or a named
    /// section does not start with `Name:`.
    pub fn parse(bytes: &[u8]) -> Result<Self, AttrError> {
        let text = decode_text(bytes);
        let mut sections: Vec<(usize, Section)> = vec![(1, Section::default())];
        let mut pending: Option<(usize, String, String)> = None;
        let mut in_gap = false;
        let flush = |pending: &mut Option<(usize, String, String)>,
                     sections: &mut Vec<(usize, Section)>|
         -> Result<(), AttrError> {
            if let Some((line, name, value)) = pending.take() {
                let section = &mut sections.last_mut().expect("main section").1;
                section.push(line, name, value)?;
            }
            Ok(())
        };
        for (i, line) in lines(&text).into_iter().enumerate() {
            let line_no = i + 1;
            if line.is_empty() {
                flush(&mut pending, &mut sections)?;
                in_gap = true;
                continue;
            }
            if let Some(more) = line.strip_prefix(' ') {
                match pending.as_mut() {
                    Some((_, _, value)) if !in_gap => value.push_str(more),
                    _ => return Err(AttrError::StrayContinuation { line: line_no }),
                }
                continue;
            }
            flush(&mut pending, &mut sections)?;
            if in_gap {
                in_gap = false;
                sections.push((line_no, Section::default()));
            }
            let (name, value) = split_header(line_no, line)?;
            let value = value.strip_prefix(' ').unwrap_or(value).to_owned();
            pending = Some((line_no, name, value));
        }
        flush(&mut pending, &mut sections)?;
        let mut iter = sections.into_iter();
        let main = iter.next().map(|(_, s)| s).unwrap_or_default();
        let mut named = Vec::new();
        for (line, section) in iter {
            if section.is_empty() {
                continue;
            }
            match section.attrs.first() {
                Some((k, v)) if k.eq_ignore_ascii_case("Name") => named.push((v.clone(), section)),
                _ => return Err(AttrError::SectionWithoutName { line }),
            }
        }
        Ok(Self {
            main,
            sections: named,
        })
    }

    /// The section named `name`, if any.
    #[must_use]
    pub fn section(&self, name: &str) -> Option<&Section> {
        self.sections
            .iter()
            .find(|(n, _)| n == name)
            .map(|(_, s)| s)
    }
}

/// Parses an application descriptor (JAD): `Name: value` lines, blank lines
/// ignored, values trimmed of spaces and tabs.
///
/// # Errors
///
/// A line has no colon or a bad name, or an attribute repeats.
pub fn parse_jad(bytes: &[u8]) -> Result<Section, AttrError> {
    let text = decode_text(bytes);
    let mut section = Section::default();
    for (i, line) in lines(&text).into_iter().enumerate() {
        let line_no = i + 1;
        if line.trim_matches([' ', '\t']).is_empty() {
            continue;
        }
        let (name, value) = split_header(line_no, line.trim_start_matches([' ', '\t']))?;
        let name = name.trim_end_matches([' ', '\t']).to_owned();
        section.push(line_no, name, value.trim_matches([' ', '\t']).to_owned())?;
    }
    Ok(section)
}
