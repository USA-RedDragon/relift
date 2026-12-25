//! Version information: `VS_FIXEDFILEINFO` and the `StringFileInfo` tables.

use super::Error;
use super::reader::Reader;

const FIXED_SIGNATURE: u32 = 0xFEEF_04BD;
const MAX_BLOCKS: usize = 1 << 12;

/// The fixed part of the version information.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Fixed {
    pub struc_version: u32,
    pub file_version: (u32, u32),
    pub product_version: (u32, u32),
    pub flags_mask: u32,
    pub flags: u32,
    pub os: u32,
    pub file_type: u32,
    pub file_subtype: u32,
    pub date: (u32, u32),
}

/// One `StringTable`: the language and code page key and its pairs.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct StringTable {
    pub key: String,
    pub entries: Vec<(String, String)>,
}

/// Decoded version information.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Info {
    pub fixed: Option<Fixed>,
    pub tables: Vec<StringTable>,
    pub translations: Vec<(u16, u16)>,
}

impl Info {
    /// The first value of a string key over all tables.
    #[must_use]
    pub fn string(&self, key: &str) -> Option<&str> {
        self.tables
            .iter()
            .flat_map(|t| t.entries.iter())
            .find(|(k, _)| k == key)
            .map(|(_, v)| v.as_str())
    }
}

struct Block<'a> {
    key: String,
    kind: u16,
    value: &'a [u8],
    children: &'a [u8],
    consumed: usize,
}

fn align4(n: usize) -> usize {
    n.div_ceil(4) * 4
}

fn block(data: &[u8]) -> Result<Block<'_>, Error> {
    let mut r = Reader::new(data, "version info");
    let len = usize::from(r.u16()?);
    let value_len = usize::from(r.u16()?);
    let kind = r.u16()?;
    if len < 6 {
        return Err(r.malformed("block length is below its header"));
    }
    let body = data.get(..len).ok_or_else(|| r.truncated())?;
    let mut r = Reader::at(body, 6, "version info");
    let key = r.wstr()?;
    r.pos = align4(r.pos).min(body.len());
    let size = if kind == 1 { value_len * 2 } else { value_len };
    let value = r.take(size)?;
    let start = align4(r.pos).min(body.len());
    Ok(Block {
        key,
        kind,
        value,
        children: &body[start..],
        consumed: align4(len),
    })
}

fn blocks<'a>(mut data: &'a [u8], count: &mut usize) -> Result<Vec<Block<'a>>, Error> {
    let mut out = Vec::new();
    while !data.is_empty() {
        *count += 1;
        if *count > MAX_BLOCKS {
            return Err(Error::Limit {
                what: "version blocks",
            });
        }
        let b = block(data)?;
        data = data.get(b.consumed..).unwrap_or(&[]);
        out.push(b);
    }
    Ok(out)
}

fn text(value: &[u8]) -> Result<String, Error> {
    let mut r = Reader::new(value, "version string");
    let s = r.wstr_counted(value.len() / 2)?;
    Ok(s.trim_end_matches('\0').to_string())
}

fn fixed(value: &[u8]) -> Result<Fixed, Error> {
    let mut r = Reader::new(value, "fixed file info");
    if r.u32()? != FIXED_SIGNATURE {
        return Err(r.malformed("signature is wrong"));
    }
    let struc_version = r.u32()?;
    let file_version = (r.u32()?, r.u32()?);
    let product_version = (r.u32()?, r.u32()?);
    let flags_mask = r.u32()?;
    let flags = r.u32()?;
    let os = r.u32()?;
    let file_type = r.u32()?;
    let file_subtype = r.u32()?;
    let date = (r.u32()?, r.u32()?);
    Ok(Fixed {
        struc_version,
        file_version,
        product_version,
        flags_mask,
        flags,
        os,
        file_type,
        file_subtype,
        date,
    })
}

/// Decodes a `VS_VERSIONINFO` resource.
///
/// coverage: wince/resources version.fixed version.strings version.translation
///
/// # Errors
/// [`Error::Malformed`] for a wrong root key, signature or block length,
/// [`Error::Truncated`], [`Error::Limit`].
pub fn parse(data: &[u8]) -> Result<Info, Error> {
    let root = block(data)?;
    if root.key != "VS_VERSION_INFO" {
        return Err(Error::Malformed {
            what: "version info",
            why: "root key is not VS_VERSION_INFO",
        });
    }
    let fixed = if root.value.is_empty() {
        None
    } else {
        Some(fixed(root.value)?)
    };
    let mut count = 0;
    let mut tables = Vec::new();
    let mut translations = Vec::new();
    for child in blocks(root.children, &mut count)? {
        match child.key.as_str() {
            "StringFileInfo" => {
                for t in blocks(child.children, &mut count)? {
                    let mut entries = Vec::new();
                    for s in blocks(t.children, &mut count)? {
                        let value = if s.kind == 1 {
                            text(s.value)?
                        } else {
                            String::new()
                        };
                        entries.push((s.key, value));
                    }
                    tables.push(StringTable {
                        key: t.key,
                        entries,
                    });
                }
            }
            "VarFileInfo" => {
                for v in blocks(child.children, &mut count)? {
                    if v.key == "Translation" {
                        if v.value.len() % 4 != 0 {
                            return Err(Error::Malformed {
                                what: "translation",
                                why: "length is not a multiple of 4",
                            });
                        }
                        for p in v.value.as_chunks::<4>().0 {
                            translations.push((
                                u16::from_le_bytes([p[0], p[1]]),
                                u16::from_le_bytes([p[2], p[3]]),
                            ));
                        }
                    }
                }
            }
            _ => {}
        }
    }
    Ok(Info {
        fixed,
        tables,
        translations,
    })
}
