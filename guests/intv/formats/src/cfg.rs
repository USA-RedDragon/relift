//! The CFG file that goes with a BIN image (the jzIntv and SDK-1600
//! dialect, as the LUIGI specification documents it). Sections relift reads:
//! `[mapping]` (`$lo - $hi = $addr`, optionally `PAGE n`), `[preload]`,
//! `[memattr]` (`$lo - $hi = RAM|ROM|WOM 8|16`), `[bankswitch]`
//! (`$lo - $hi`) and `[vars]` (`name = value`). Other sections (keys,
//! labels, disassembler hints) are skipped; `;` starts a comment.

use crate::error::{Error, Result};
use crate::map::{MemAttr, MemKind, Range};

/// One `[mapping]` line: BIN words `lo..=hi` placed at `addr`.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Mapping {
    /// First word offset in the BIN.
    pub lo: u32,
    /// Last word offset in the BIN.
    pub hi: u32,
    /// The CP1610 address of the first word.
    pub addr: u16,
    /// The Mattel page, for a paged segment.
    pub page: Option<u8>,
}

/// One `[preload]` line: BIN words `lo..=hi` loaded into the cartridge
/// memory at `at`.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct PreloadLine {
    /// First word offset in the BIN.
    pub lo: u32,
    /// Last word offset in the BIN.
    pub hi: u32,
    /// The cartridge address.
    pub at: u32,
}

/// A parsed CFG file.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct Cfg {
    /// `[mapping]`, in file order.
    pub mapping: Vec<Mapping>,
    /// `[preload]`, in file order.
    pub preload: Vec<PreloadLine>,
    /// `[memattr]`, in file order.
    pub memattr: Vec<MemAttr>,
    /// `[bankswitch]`, in file order.
    pub bankswitch: Vec<Range>,
    /// `[vars]`, in file order (a name may repeat).
    pub vars: Vec<(String, String)>,
    /// Section names the reader skipped.
    pub skipped: Vec<String>,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Section {
    Mapping,
    Preload,
    Memattr,
    Bankswitch,
    Vars,
    Other,
    None,
}

impl Cfg {
    /// Parse a CFG file.
    ///
    /// coverage: intv/formats cfg.mapping cfg.page cfg.preload cfg.memattr cfg.bankswitch cfg.vars
    ///
    /// # Errors
    ///
    /// A line in a section relift reads does not parse.
    pub fn parse(text: &str) -> Result<Cfg> {
        let mut cfg = Cfg::default();
        let mut sec = Section::None;
        for (i, raw) in text.lines().enumerate() {
            let line_no = i + 1;
            let err = |msg: &str| Error::Cfg {
                line: line_no,
                msg: msg.to_string(),
            };
            let line = strip_comment(raw).trim();
            if line.is_empty() {
                continue;
            }
            if let Some(name) = line.strip_prefix('[') {
                let name = name
                    .strip_suffix(']')
                    .ok_or_else(|| err("section header without ]"))?
                    .trim()
                    .to_ascii_lowercase();
                sec = match name.as_str() {
                    "mapping" => Section::Mapping,
                    "preload" => Section::Preload,
                    "memattr" => Section::Memattr,
                    "bankswitch" => Section::Bankswitch,
                    "vars" => Section::Vars,
                    _ => {
                        cfg.skipped.push(name);
                        Section::Other
                    }
                };
                continue;
            }
            match sec {
                Section::Mapping => {
                    let (r, rhs) = range_eq(line).map_err(|m| err(&m))?;
                    let mut toks = rhs.split_whitespace();
                    let addr = toks.next().ok_or_else(|| err("mapping has no address"))?;
                    let addr = word(addr).map_err(|m| err(&m))?;
                    let page = match (toks.next(), toks.next()) {
                        (None, _) => None,
                        (Some(k), Some(p)) if k.eq_ignore_ascii_case("page") => {
                            let p = number(p).map_err(|m| err(&m))?;
                            if p > 15 {
                                return Err(err("page is not 0 to 15"));
                            }
                            Some(p as u8)
                        }
                        _ => return Err(err("mapping takes only PAGE after the address")),
                    };
                    if toks.next().is_some() {
                        return Err(err("text after the page number"));
                    }
                    cfg.mapping.push(Mapping {
                        lo: r.0,
                        hi: r.1,
                        addr,
                        page,
                    });
                }
                Section::Preload => {
                    let (r, rhs) = range_eq(line).map_err(|m| err(&m))?;
                    let at = number(rhs.trim()).map_err(|m| err(&m))?;
                    cfg.preload.push(PreloadLine {
                        lo: r.0,
                        hi: r.1,
                        at,
                    });
                }
                Section::Memattr => {
                    let (r, rhs) = range_eq(line).map_err(|m| err(&m))?;
                    let mut toks = rhs.split_whitespace();
                    let kind = match toks.next().map(str::to_ascii_uppercase).as_deref() {
                        Some("RAM") => MemKind::Ram,
                        Some("ROM") => MemKind::Rom,
                        Some("WOM") => MemKind::Wom,
                        _ => return Err(err("memattr kind is not RAM, ROM or WOM")),
                    };
                    let width = match toks.next() {
                        Some("8") => 8,
                        Some("16") => 16,
                        _ => return Err(err("memattr width is not 8 or 16")),
                    };
                    cfg.memattr.push(MemAttr {
                        range: addr_range(r).map_err(|m| err(&m))?,
                        kind,
                        width,
                    });
                }
                Section::Bankswitch => {
                    let r = range(line).map_err(|m| err(&m))?;
                    cfg.bankswitch.push(addr_range(r).map_err(|m| err(&m))?);
                }
                Section::Vars => {
                    let (name, value) = line
                        .split_once('=')
                        .ok_or_else(|| err("variable without ="))?;
                    let name = name.trim().to_ascii_lowercase();
                    if name.is_empty() {
                        return Err(err("variable without a name"));
                    }
                    cfg.vars.push((name, unquote(value.trim())));
                }
                Section::Other => {}
                Section::None => return Err(err("line before the first section")),
            }
        }
        Ok(cfg)
    }

    /// The last value of variable `name`.
    #[must_use]
    pub fn var(&self, name: &str) -> Option<&str> {
        self.vars
            .iter()
            .rev()
            .find(|(n, _)| n == name)
            .map(|(_, v)| v.as_str())
    }
}

fn strip_comment(line: &str) -> &str {
    let mut quoted = false;
    for (i, c) in line.char_indices() {
        match c {
            '"' => quoted = !quoted,
            ';' if !quoted => return &line[..i],
            _ => {}
        }
    }
    line
}

fn unquote(v: &str) -> String {
    v.strip_prefix('"')
        .and_then(|s| s.strip_suffix('"'))
        .unwrap_or(v)
        .to_string()
}

/// A CFG number: `$` hex; only digits is decimal; digits with `A`-`F` is
/// hex (the jzIntv rule).
///
/// # Errors
///
/// The text is not a number.
pub fn number(t: &str) -> std::result::Result<u32, String> {
    let t = t.trim();
    let (digits, radix) = if let Some(h) = t.strip_prefix('$') {
        (h, 16)
    } else if let Some(h) = t.strip_prefix("0x").or_else(|| t.strip_prefix("0X")) {
        (h, 16)
    } else if !t.is_empty() && t.bytes().all(|b| b.is_ascii_digit()) {
        (t, 10)
    } else {
        (t, 16)
    };
    u32::from_str_radix(digits, radix).map_err(|_| format!("{t:?} is not a number"))
}

fn word(t: &str) -> std::result::Result<u16, String> {
    let n = number(t)?;
    u16::try_from(n).map_err(|_| format!("{t:?} is not a 16-bit address"))
}

fn range(t: &str) -> std::result::Result<(u32, u32), String> {
    let (a, b) = t
        .split_once('-')
        .ok_or_else(|| format!("{t:?} is not a range lo - hi"))?;
    let (lo, hi) = (number(a)?, number(b)?);
    if hi < lo {
        return Err(format!("range {t:?} runs backwards"));
    }
    Ok((lo, hi))
}

fn range_eq(t: &str) -> std::result::Result<((u32, u32), &str), String> {
    let (l, r) = t.split_once('=').ok_or_else(|| format!("{t:?} has no ="))?;
    Ok((range(l)?, r))
}

fn addr_range(r: (u32, u32)) -> std::result::Result<Range, String> {
    match (u16::try_from(r.0), u16::try_from(r.1)) {
        (Ok(lo), Ok(hi)) => Ok(Range { lo, hi }),
        _ => Err("address range past $FFFF".to_string()),
    }
}
