//! The `[prompts]` table of `relift.toml`: which of the game's files show
//! buttons, and where.
//!
//! ```toml
//! [prompts]
//! label_font = "Font2/Scalable/ClarimoUDPE-DemiBold.Nin_Ounce_NVN2.bfotf.zs"
//!
//! [[prompts.font]]
//! file = "Font2/Scalable/External.Nin_Ounce_NVN2.bfotf.zs"
//!
//! [prompts.font.codes]
//! E040 = "a"
//! E05E = "lstick_y+ lstick_x- lstick_y- lstick_x+"
//! ```
//!
//! Paths are inside the game's own file system (a Switch RomFS, a DS
//! NitroFS, a Linux guest's tree). `label_font` is the game font relift's
//! drawn glyphs take their letters from. Each `[[prompts.font]]` is a font
//! whose glyphs at the listed code points (hex) are buttons: the value names
//! the controls the glyph stands for, space separated, each
//! `[<port>.]<control>[+|-]` (port `p1` when left out; `+`/`-` one half of an
//! axis control). Several controls draw together: the keys that move
//! something as on a keyboard, a stick's ways as arrows. A guest may read
//! settings of its own from `[prompts.<guest>]` (the file containers it
//! knows), which this table keeps as they are.

use std::collections::BTreeMap;
use std::fmt;

use crate::art::Way;

/// A control a prompt stands for.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct SlotControl {
    /// The port id.
    pub port: String,
    /// The control id.
    pub control: String,
    /// 1 or -1 for one half of an axis control, 0 for the whole control.
    pub half: i8,
}

impl SlotControl {
    /// The way the control moves something: a half of a control whose id ends in `_x` or `_y`, or a control whose id
    /// ends in `up`, `down`, `left` or `right` (a d-pad's).
    pub fn way(&self) -> Option<Way> {
        let last = self.control.rsplit('_').next();
        match (last, self.half) {
            (Some("x"), 1) | (Some("right"), 0) => Some(Way::Right),
            (Some("x"), -1) | (Some("left"), 0) => Some(Way::Left),
            (Some("y"), 1) | (Some("up"), 0) => Some(Way::Up),
            (Some("y"), -1) | (Some("down"), 0) => Some(Way::Down),
            _ => None,
        }
    }

    fn parse(text: &str) -> Result<SlotControl, Error> {
        let (body, half) = if let Some(b) = text.strip_suffix('+') {
            (b, 1)
        } else if let Some(b) = text.strip_suffix('-') {
            (b, -1)
        } else {
            (text, 0)
        };
        let (port, control) = body.split_once('.').unwrap_or(("p1", body));
        let ok =
            |s: &str| !s.is_empty() && s.chars().all(|c| c.is_ascii_alphanumeric() || c == '_');
        if !ok(port) || !ok(control) {
            return Err(Error(format!("`{text}` is not [<port>.]<control>[+|-]")));
        }
        Ok(SlotControl {
            port: port.into(),
            control: control.into(),
            half,
        })
    }
}

/// A font whose glyphs at some code points are buttons.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct FontEntry {
    /// The file, in the game's file system.
    pub file: String,
    /// Each button code point and the controls it stands for.
    pub codes: BTreeMap<u32, Vec<SlotControl>>,
}

/// The `[prompts]` table.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct Table {
    /// The game font the drawn glyphs' letters come from.
    pub label_font: Option<String>,
    /// The fonts with button glyphs.
    pub fonts: Vec<FontEntry>,
    /// `[prompts.<guest>]` tables, for the guest's own settings.
    pub guest: BTreeMap<String, toml::Table>,
}

/// A `[prompts]` table that is not as described in the module docs.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Error(pub String);

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "[prompts]: {}", self.0)
    }
}

impl std::error::Error for Error {}

impl Table {
    /// The `[prompts]` table of a parsed `relift.toml`; None when it has none.
    ///
    /// # Errors
    ///
    /// A key has the wrong type, a code is not hex, or a control is malformed.
    pub fn from_manifest(doc: &toml::Table) -> Result<Option<Table>, Error> {
        let Some(v) = doc.get("prompts") else {
            return Ok(None);
        };
        let t = v.as_table().ok_or_else(|| Error("is not a table".into()))?;
        let mut out = Table::default();
        for (k, v) in t {
            match (k.as_str(), v) {
                ("label_font", toml::Value::String(s)) => out.label_font = Some(s.clone()),
                ("font", toml::Value::Array(a)) => {
                    for f in a {
                        out.fonts.push(font_entry(f)?);
                    }
                }
                (_, toml::Value::Table(g)) => {
                    out.guest.insert(k.clone(), g.clone());
                }
                _ => return Err(Error(format!("`{k}` is not a key of [prompts]"))),
            }
        }
        Ok(Some(out))
    }
}

fn font_entry(v: &toml::Value) -> Result<FontEntry, Error> {
    let t = v
        .as_table()
        .ok_or_else(|| Error("prompts.font holds a non-table".into()))?;
    let file = t
        .get("file")
        .and_then(toml::Value::as_str)
        .ok_or_else(|| Error("prompts.font needs file = \"<path>\"".into()))?
        .to_string();
    let mut codes = BTreeMap::new();
    let c = t
        .get("codes")
        .and_then(toml::Value::as_table)
        .ok_or_else(|| Error(format!("prompts.font {file}: needs a codes table")))?;
    for (k, v) in c {
        let code = u32::from_str_radix(k.trim_start_matches("U+"), 16).map_err(|_| {
            Error(format!(
                "prompts.font {file}: `{k}` is not a hex code point"
            ))
        })?;
        let s = v
            .as_str()
            .ok_or_else(|| Error(format!("prompts.font {file}: {k} is not a string")))?;
        let controls = s
            .split_whitespace()
            .map(SlotControl::parse)
            .collect::<Result<Vec<_>, _>>()?;
        if controls.is_empty() {
            return Err(Error(format!("prompts.font {file}: {k} names no control")));
        }
        codes.insert(code, controls);
    }
    for k in t.keys() {
        if k != "file" && k != "codes" {
            return Err(Error(format!(
                "prompts.font {file}: `{k}` is not a key of it"
            )));
        }
    }
    Ok(FontEntry { file, codes })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn reads_fonts_codes_controls_and_guest_tables() {
        let doc: toml::Table = toml::from_str(
            r#"
            [prompts]
            label_font = "Font/Label.otf"
            [[prompts.font]]
            file = "Font/Icons.otf"
            [prompts.font.codes]
            E040 = "a"
            E05E = "lstick_y+ p2.lstick_x-"
            [prompts.switch]
            size_table = "x"
            "#,
        )
        .expect("toml");
        let t = Table::from_manifest(&doc).expect("table").expect("some");
        assert_eq!(t.label_font.as_deref(), Some("Font/Label.otf"));
        let f = &t.fonts[0];
        assert_eq!(f.codes[&0xE040][0].control, "a");
        let s = &f.codes[&0xE05E];
        assert_eq!(
            (s[0].way(), s[1].port.as_str(), s[1].way()),
            (Some(Way::Up), "p2", Some(Way::Left))
        );
        assert!(t.guest.contains_key("switch"));
    }

    #[test]
    fn refuses_a_code_that_is_not_hex() {
        let doc: toml::Table =
            toml::from_str("[[prompts.font]]\nfile = \"f\"\n[prompts.font.codes]\nzz = \"a\"")
                .expect("toml");
        assert!(Table::from_manifest(&doc).is_err());
    }
}
