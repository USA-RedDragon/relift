//! Every lifting template the generators wrote reads the instruction word
//! only inside it: a read `(w >> lo) & mask` of a `word: u32` template ends
//! at bit 32 at the latest. A word slice that took the width of an
//! extension instead of its own reads past the word, so this holds over
//! the real output of every generator under `cpus/` (or under
//! `RELIFT_GENERATED_ROOT/cpus`, to check a fresh regeneration).

use std::fs;
use std::path::{Path, PathBuf};

fn root() -> PathBuf {
    match std::env::var_os("RELIFT_GENERATED_ROOT") {
        Some(r) => PathBuf::from(r),
        None => Path::new(env!("CARGO_MANIFEST_DIR")).join("../.."),
    }
}

/// The `.rs` files under `dir` whose path has a `generated` component.
fn generated(dir: &Path, inside: bool, out: &mut Vec<PathBuf>) {
    let Ok(es) = fs::read_dir(dir) else {
        return;
    };
    for e in es.flatten() {
        let p = e.path();
        let gen_ = inside
            || p.file_stem()
                .and_then(|s| s.to_str())
                .is_some_and(|s| s.starts_with("generated"));
        if p.is_dir() {
            generated(&p, gen_, out);
        } else if gen_ && p.extension().is_some_and(|x| x == "rs") {
            out.push(p);
        }
    }
}

/// The word reads `(lo, mask)` of `text`.
fn reads(text: &str) -> Vec<(u32, u128)> {
    let mut out = Vec::new();
    let mut rest = text;
    while let Some(i) = rest.find("(w >> ") {
        rest = &rest[i + 6..];
        let Some((lo, tail)) = rest.split_once(')') else {
            break;
        };
        let Ok(lo) = lo.trim().parse::<u32>() else {
            continue;
        };
        let Some(m) = tail.trim_start().strip_prefix("& 0x") else {
            continue;
        };
        let m: String = m
            .chars()
            .take_while(|c| c.is_ascii_hexdigit() || *c == '_')
            .filter(|c| *c != '_')
            .collect();
        if let Ok(m) = u128::from_str_radix(&m, 16) {
            out.push((lo, m));
        }
    }
    out
}

/// The word reads of every `word: u32` template in `text` that pass bit
/// 32, with the template's name.
fn past_the_word(text: &str) -> (usize, Vec<String>) {
    let (mut n, mut bad) = (0, Vec::new());
    for f in text.split("\npub(super) fn ").skip(1) {
        let Some((name, body)) = f.split_once('(') else {
            continue;
        };
        if !body.starts_with("word: u32") || !body.contains("let w = u128::from(word);") {
            continue;
        }
        let body = body.split("\n}\n").next().unwrap_or(body);
        for (lo, m) in reads(body) {
            n += 1;
            let top = lo + (128 - m.leading_zeros());
            if top > 32 {
                bad.push(format!("{name}: (w >> {lo}) & {m:#x}"));
            }
        }
    }
    (n, bad)
}

#[test]
fn past_the_word_finds_a_widened_slice() {
    let t = "\npub(super) fn Ila(word: u32, b: &mut Builder) {\n    \
             let w = u128::from(word);\n    \
             let s1: u128 = (w >> 7) & 0xffffffff;\n    \
             let s2: u128 = (w >> 7) & 0x3ffff;\n}\n";
    let (n, bad) = past_the_word(t);
    assert_eq!(n, 2);
    assert_eq!(bad, ["Ila: (w >> 7) & 0xffffffff"]);
}

#[test]
fn generated_templates_read_only_the_word() {
    let mut files = Vec::new();
    generated(&root().join("cpus"), false, &mut files);
    files.sort();
    let (mut n, mut bad) = (0, Vec::new());
    for f in &files {
        let text = fs::read_to_string(f).unwrap();
        let (k, b) = past_the_word(&text);
        n += k;
        bad.extend(b.into_iter().map(|b| format!("{}: {b}", f.display())));
    }
    assert!(n > 1000, "only {n} word reads in {} files", files.len());
    assert!(
        bad.is_empty(),
        "{} of {n} word reads pass the word:\n{}",
        bad.len(),
        bad.join("\n")
    );
}
