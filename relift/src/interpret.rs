//! The `[interpret]` table in `relift.toml`: lifted functions a dev run
//! found writing their own code while they ran (docs/abi.md section 6.1).
//! Their lifted copy would run the bytes it was lifted from, so the build
//! names them to the runtime, which runs them through the run-time code
//! engine from the start; the stats line counts those runs apart.
//!
//! The runtime appends each function's guest entry to the file
//! [`LOG`] in the project directory when `relift run` (or the corpus check)
//! points `RELIFT_SELF_WRITE_LOG` there; the next build moves its entries
//! into the table, by module and offset like the hints:
//!
//! ```toml
//! [interpret]
//! code = ["self_patch.static+0x13000"]
//! ```

use std::collections::BTreeSet;
use std::path::Path;

use crate::hints::Hint;
use crate::import::BoxError;

/// The log the runtime appends guest entries to, in the project directory.
pub const LOG: &str = "self-written.log";

/// The entries of the `[interpret]` table of the relift.toml text `text`.
///
/// # Errors
///
/// Text that is not TOML, or an entry that does not parse.
pub fn parse(text: &str) -> Result<BTreeSet<Hint>, BoxError> {
    let table: toml::Table = text.parse()?;
    let Some(code) = table.get("interpret").and_then(|h| h.get("code")) else {
        return Ok(BTreeSet::new());
    };
    code.as_array()
        .ok_or("interpret.code is not an array")?
        .iter()
        .map(|v| {
            let hint = Hint::parse(v.as_str().ok_or("interpret.code holds a non-string")?)?;
            if hint.bank.is_some() {
                return Err("interpret.code does not take bank numbers".into());
            }
            Ok(hint)
        })
        .collect()
}

/// `text` with its `[interpret]` table replaced by one holding `set`.
pub fn with_table(text: &str, set: &BTreeSet<Hint>) -> String {
    let mut out = String::new();
    let mut inside = false;
    for line in text.lines() {
        let t = line.trim();
        if t.starts_with('[') {
            inside = t == "[interpret]";
        }
        if !inside {
            out.push_str(line);
            out.push('\n');
        }
    }
    while out.ends_with("\n\n") {
        out.pop();
    }
    if set.is_empty() {
        return out;
    }
    out.push_str("\n[interpret]\n# Lifted functions a dev run found writing their own code; they run as code written at run time.\ncode = [\n");
    for h in set {
        out.push_str(&format!("    \"{}\",\n", h.text()));
    }
    out.push_str("]\n");
    out
}

/// The guest addresses a log text lists, one `0x` hex number per line.
pub fn log_entries(text: &str) -> BTreeSet<u64> {
    text.lines()
        .filter_map(|l| u64::from_str_radix(l.trim().strip_prefix("0x")?, 16).ok())
        .collect()
}

/// Moves the entries of the log at `log` into the `[interpret]` table of
/// the relift.toml at `toml`, naming each by the module of `modules` (name,
/// base, size) that holds it, and returns the table's entries as guest
/// addresses. The log is emptied once its entries are in the table.
///
/// # Errors
///
/// A file that cannot be read, parsed or written.
pub fn update(
    toml: &Path,
    log: &Path,
    modules: &[(String, u64, u64)],
) -> Result<Vec<u64>, BoxError> {
    let text = std::fs::read_to_string(toml).map_err(|e| format!("{}: {e}", toml.display()))?;
    let mut set = parse(&text).map_err(|e| format!("{}: {e}", toml.display()))?;
    if let Ok(l) = std::fs::read_to_string(log) {
        let before = set.len();
        for a in log_entries(&l) {
            if let Some((name, base, _)) = modules.iter().find(|(_, b, n)| (*b..b + n).contains(&a))
            {
                set.insert(Hint {
                    bank: None,
                    module: name.clone(),
                    offset: a - base,
                });
            }
        }
        if set.len() != before {
            relift_cache::write_if_changed(toml, with_table(&text, &set).as_bytes())?;
        }
        relift_cache::write_if_changed(log, b"")?;
    }
    Ok(set
        .iter()
        .filter_map(|h| {
            modules
                .iter()
                .find(|(n, _, _)| *n == h.module)
                .map(|(_, b, _)| b + h.offset)
        })
        .collect())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_table_round_trips_and_keeps_the_rest() {
        let t = "[game]\nguest = \"linux\"\n";
        let set: BTreeSet<Hint> = [Hint {
            bank: None,
            module: "p.static".into(),
            offset: 0x13000,
        }]
        .into();
        let out = with_table(t, &set);
        assert!(out.starts_with(t), "{out}");
        assert_eq!(parse(&out).unwrap(), set);
        assert_eq!(with_table(&out, &BTreeSet::new()), t);
    }

    #[test]
    fn the_log_lists_hex_entries() {
        let e = log_entries("0x1013000\n0x10\nnot\n0x1013000\n");
        assert_eq!(e, [0x10, 0x101_3000].into());
    }
}
