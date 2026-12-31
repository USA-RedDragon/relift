//! Guest code addresses recorded by `relift run` or `relift report`.
//! `relift build` takes these as additional discovery roots.
//!
//! The list is the `[hints]` table, which relift owns and rewrites as a
//! whole at the end of the file; the rest of the file is kept as written:
//!
//! ```toml
//! [hints]
//! code = ["main+0x170c0"]
//! ```
//!
//! A banked module also names the bank that held the instruction.

use std::collections::BTreeSet;
use std::path::Path;

use crate::import::BoxError;

pub use relift_stage::Hint;

/// The hints of the relift.toml text `text`.
///
/// # Errors
///
/// Text that is not TOML, or a hint entry that does not parse.
pub fn parse(text: &str) -> Result<BTreeSet<Hint>, BoxError> {
    let table: toml::Table = text.parse()?;
    let Some(code) = table.get("hints").and_then(|h| h.get("code")) else {
        return Ok(BTreeSet::new());
    };
    code.as_array()
        .ok_or("hints.code is not an array")?
        .iter()
        .map(|v| Hint::parse(v.as_str().ok_or("hints.code holds a non-string")?))
        .collect()
}

/// The hints in the relift.toml at `path`; none when the file has no list.
///
/// # Errors
///
/// A file that cannot be read or does not parse.
pub fn read(path: &Path) -> Result<BTreeSet<Hint>, BoxError> {
    let text = std::fs::read_to_string(path).map_err(|e| format!("{}: {e}", path.display()))?;
    parse(&text).map_err(|e| format!("{}: {e}", path.display()).into())
}

/// Read roots for a build that does not switch banks.
pub(crate) fn read_flat(path: &Path) -> Result<BTreeSet<Hint>, BoxError> {
    let hints = read(path)?;
    if let Some(h) = hints.iter().find(|h| h.bank.is_some()) {
        return Err(format!("Hint {} names a bank in a module without banks.", h.text()).into());
    }
    Ok(hints)
}

/// `text` with its `[hints]` table replaced by one holding `hints`.
pub fn with_hints(text: &str, hints: &BTreeSet<Hint>) -> String {
    let mut out = String::new();
    let mut inside = false;
    for line in text.lines() {
        let t = line.trim();
        if t.starts_with('[') {
            inside = t == "[hints]";
        }
        if !inside {
            out.push_str(line);
            out.push('\n');
        }
    }
    while out.ends_with("\n\n") {
        out.pop();
    }
    if hints.is_empty() {
        return out;
    }
    out.push_str(
        "\n[hints]\n# Code that relift run hot-loaded or relift report added; relift build lifts it as roots.\ncode = [\n",
    );
    for h in hints {
        out.push_str(&format!("    \"{}\",\n", h.text()));
    }
    out.push_str("]\n");
    out
}

/// Adds `new` to the hints of the relift.toml at `path`; returns the ones
/// that were not there before.
///
/// # Errors
///
/// A file that cannot be read, parsed or written.
pub fn add(path: &Path, new: &[Hint]) -> Result<Vec<Hint>, BoxError> {
    let text = std::fs::read_to_string(path).map_err(|e| format!("{}: {e}", path.display()))?;
    let mut hints = parse(&text).map_err(|e| format!("{}: {e}", path.display()))?;
    let added: Vec<Hint> = new
        .iter()
        .filter(|h| hints.insert((*h).clone()))
        .cloned()
        .collect();
    if !added.is_empty() {
        relift_cache::write_if_changed(path, with_hints(&text, &hints).as_bytes())?;
    }
    Ok(added)
}

#[cfg(test)]
mod tests {
    use super::*;

    const GAME: &str = "# The project file, written by relift import.\n\n[game]\nguest = \"switch\"\n\n[[game.module]]\nname = \"main\"\n";

    fn h(m: &str, o: u64) -> Hint {
        Hint {
            bank: None,
            module: m.into(),
            offset: o,
        }
    }

    #[test]
    fn a_bank_distinguishes_hints_at_the_same_offset() {
        let hints = parse(
            r#"[hints]
code = ["rom+0x123@2", "rom+0x123@0", "rom+0x4123@fixed", "main+0x123"]"#,
        )
        .unwrap();
        assert_eq!(hints.len(), 4);
        assert_eq!(parse(&with_hints(GAME, &hints)).unwrap(), hints);
        for bad in [
            "rom+0x123@",
            "rom+0x123@-1",
            "rom+0x123@1@2",
            "rom+0x123@4294967296",
        ] {
            assert!(Hint::parse(bad).is_err(), "{bad}");
        }
    }

    #[test]
    fn a_bank_must_supply_the_requested_byte() {
        use relift_stage::{Bank, BankLayout, RootModule};
        let m = RootModule {
            module: "rom",
            outside: "outside ROM",
            banks: Some(BankLayout {
                file: "cart",
                base: 0x2000,
                fixed: 0x4000,
                size: 0x1000,
                limit: 4,
                accepts: |_| true,
            }),
        };
        let layout = m.banks.as_ref().unwrap();
        let root = |s| m.banked_root(&Hint::parse(s).unwrap(), 0x3000);
        assert_eq!(root("rom+0x23@2").unwrap(), (0x2023, Bank::Selected(2)));
        assert_eq!(root("rom+0x2023@fixed").unwrap(), (0x4023, Bank::Fixed));
        assert_eq!(layout.rom_offset(0x4023, Bank::Fixed, 0x3000), Some(0x2023));
        assert_eq!(layout.rom_offset(0x4a23, Bank::Fixed, 0x800), Some(0x223));
        assert_eq!(layout.rom_offset(0x2000, Bank::Selected(0), 0x5000), None);
        for s in [
            "rom+0x23@3",
            "rom+0x23@fixed",
            "rom+0x2023@2",
            "other+0x23@2",
            "rom+0x1000@0",
            "rom+0xffffffffffffffff@0",
        ] {
            assert!(root(s).is_err(), "{s}");
        }
        let why = root("rom+0x23").unwrap_err().to_string();
        assert!(why.contains("@<number>") && why.contains("@fixed"));
    }

    #[test]
    fn a_hint_round_trips_through_its_text() {
        let x = h("rtld-x", 0x170c0);
        assert_eq!(x.text(), "rtld-x+0x170c0");
        assert_eq!(Hint::parse(&x.text()).unwrap(), x);
        assert!(Hint::parse("main+170c0").is_err());
        assert!(Hint::parse("+0x10").is_err());
        assert!(Hint::parse("main").is_err());
    }

    #[test]
    fn the_hints_table_is_replaced_and_the_rest_kept() {
        let one: BTreeSet<Hint> = [h("main", 0x40)].into();
        let t = with_hints(GAME, &one);
        assert!(t.starts_with(GAME), "{t}");
        assert_eq!(parse(&t).unwrap(), one);
        let two: BTreeSet<Hint> = [h("main", 0x40), h("sdk", 0x8)].into();
        let t2 = with_hints(&t, &two);
        assert_eq!(t2.matches("[hints]").count(), 1, "{t2}");
        assert_eq!(parse(&t2).unwrap(), two);
        assert_eq!(parse(GAME).unwrap(), BTreeSet::new());
        assert_eq!(with_hints(&t2, &BTreeSet::new()), GAME);
    }

    #[test]
    fn a_table_after_the_hints_is_kept() {
        let t = format!("{GAME}\n[hints]\ncode = [\"main+0x4\"]\n\n[other]\nx = 1\n");
        let more: BTreeSet<Hint> = [h("main", 0x4), h("main", 0x8)].into();
        let out = with_hints(&t, &more);
        let v: toml::Table = out.parse().unwrap();
        assert_eq!(v["other"]["x"].as_integer(), Some(1));
        assert_eq!(parse(&out).unwrap(), more);
    }
}
