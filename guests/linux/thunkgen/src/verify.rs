//! Checks the generator's layouts against clang's: runs `zig cc
//! -fdump-record-layouts-complete` for a target and compares every named
//! record's size, alignment and member offsets with [`crate::abi`].

use std::collections::BTreeMap;

use crate::Error;
use crate::abi::{Abi, Layouts};
use crate::cparse::Input;
use crate::model::Api;

/// One record as clang lays it out.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Dumped {
    /// Size in bytes.
    pub size: u64,
    /// Alignment in bytes.
    pub align: u64,
    /// Bit offset of each direct member, in order.
    pub fields: Vec<u64>,
}

/// Parses clang's record layout dump into records keyed by their printed
/// name (`struct z_stream_s`, `union SDL_Event`); anonymous ones are left out.
pub fn parse_dump(text: &str) -> BTreeMap<String, Dumped> {
    let mut out = BTreeMap::new();
    let mut cur: Option<(String, Dumped)> = None;
    for line in text.lines() {
        if line.starts_with("*** Dumping AST Record Layout") {
            cur = None;
            continue;
        }
        let Some((left, right)) = line.split_once(" | ") else {
            continue;
        };
        let left = left.trim();
        if left.is_empty() {
            if let Some(rest) = right.trim().strip_prefix("[sizeof=")
                && let Some((name, mut d)) = cur.take()
            {
                let mut parts = rest.trim_end_matches(']').split(", ");
                d.size = parts.next().and_then(|s| s.parse().ok()).unwrap_or(0);
                for p in parts {
                    if let Some(a) = p.strip_prefix("align=") {
                        d.align = a.parse().unwrap_or(0);
                    }
                }
                if !name.contains("(unnamed") && !name.contains("(anonymous") {
                    out.entry(name).or_insert(d);
                }
            }
            continue;
        }
        let depth = right.len() - right.trim_start().len();
        let (byte, bit) = match left.split_once(':') {
            Some((b, r)) => (
                b.parse::<u64>().unwrap_or(0),
                r.split('-')
                    .next()
                    .and_then(|x| x.parse::<u64>().ok())
                    .unwrap_or(0),
            ),
            None => (left.parse::<u64>().unwrap_or(0), 0),
        };
        if depth == 0 {
            cur = Some((
                right.trim().to_string(),
                Dumped {
                    size: 0,
                    align: 0,
                    fields: Vec::new(),
                },
            ));
        } else if depth == 2
            && let Some((_, d)) = cur.as_mut()
        {
            d.fields.push(byte * 8 + bit);
        }
    }
    out
}

/// Runs clang's layout dump for the input's headers.
pub fn clang_dump(inp: &Input<'_>) -> Result<String, Error> {
    crate::cparse::clang(inp, Some("-fdump-record-layouts-complete"), "")
}

/// Compares every named complete record of `api` under `abi` with clang's
/// dump; returns the number compared and one line per difference. clang's
/// dump lays out a record whose `packed` attribute follows its closing brace
/// as if unpacked, so records with a packed one inside are left to the
/// generated layout asserts.
pub fn compare(abi: Abi, api: &Api, dump: &BTreeMap<String, Dumped>) -> (usize, Vec<String>) {
    let mut l = Layouts::new(abi, api);
    let mut n = 0;
    let mut diffs = Vec::new();
    for (i, r) in api.records.iter().enumerate() {
        if !r.complete || r.tag.is_empty() {
            continue;
        }
        let key = r.spelling();
        let Some(d) = dump.get(&key) else { continue };
        if packed_inside(api, i, 0) {
            continue;
        }
        n += 1;
        match l.record(i) {
            Ok(rl) => {
                let mine: Vec<u64> = rl.fields.iter().map(|p| p.bit).collect();
                if rl.layout.size != d.size || rl.layout.align != d.align || mine != d.fields {
                    diffs.push(format!(
                        "{} {key}: generator size {} align {} bits {mine:?}, clang size {} align {} bits {:?}",
                        abi.name, rl.layout.size, rl.layout.align, d.size, d.align, d.fields
                    ));
                }
            }
            Err(e) => diffs.push(format!("{} {key}: {e}", abi.name)),
        }
    }
    (n, diffs)
}

fn packed_inside(api: &Api, i: usize, depth: u32) -> bool {
    let r = &api.records[i];
    if r.packed {
        return true;
    }
    if depth > 16 {
        return false;
    }
    r.fields.iter().any(|f| {
        let mut t = f.ty.strip(api);
        while let crate::model::Ty::Array(e, _) = t {
            t = e.strip(api);
        }
        matches!(t, crate::model::Ty::Record(j) if packed_inside(api, *j, depth + 1))
    })
}
