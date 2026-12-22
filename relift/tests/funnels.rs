//! The clippy funnels: `clippy.toml` disallows the subprocess and file-write
//! APIs everywhere, and exactly one function in the owning crate opts out
//! with `#[expect(clippy::disallowed_methods)]`.
//!
//! clippy enforces the disallow; this test holds the other half, that the
//! opt-out is not spread around. The lint name is built from split literals
//! so this file never spells it as code.

#[allow(dead_code, reason = "each test binary uses part of the shared readers")]
mod support;

use std::collections::BTreeMap;
use std::path::PathBuf;

use support::{ROOT, members, read, rs_files_under, tokens};

/// The lint name the walk counts.
const LINT: &str = concat!("disallowed", "_methods");

/// Opt-outs allowed per member: one funnel function each, nowhere else; relift-proc has a second,
/// `memlog::reset_peak`, which writes the kernel control file `/proc/self/clear_refs` (not an output
/// file, and relift-cache, the file writer, is not a dependency of the leaf relift-proc).
const OPT_OUTS: [(&str, usize); 2] = [("relift-cache", 1), ("relift-proc", 2)];

/// What `clippy.toml` must disallow, and the crate that owns each.
const FUNNELED: [(&str, &str); 6] = [
    ("std::process::Command::new", "relift-proc"),
    ("std::fs::write", "relift-cache"),
    ("std::fs::File::create", "relift-cache"),
    ("std::fs::OpenOptions::open", "relift-cache"),
    ("std::fs::copy", "relift-cache"),
    ("std::io::copy", "relift-cache"),
];

/// `clippy.toml` disallows every funneled path, each with a reason that
/// names its owning crate.
#[test]
fn clippy_toml_disallows_every_funneled_path() {
    let config: toml::Table = read(&PathBuf::from(ROOT).join("clippy.toml"))
        .parse()
        .unwrap();
    let rules = config["disallowed-methods"].as_array().unwrap();
    for (path, owner) in FUNNELED {
        let matches: Vec<_> = rules
            .iter()
            .filter(|rule| rule.get("path").and_then(toml::Value::as_str) == Some(path))
            .collect();
        assert_eq!(matches.len(), 1, "expected one active rule for {path}");
        let reason = matches[0]["reason"].as_str().unwrap();
        assert!(
            reason.contains(&owner.replace('-', "_")),
            "{path}: expected {owner} in {reason}"
        );
    }
}

fn owns_opt_out(source: &str, function: &str) -> bool {
    let code = support::code_only(source);
    let code = code.split_whitespace().collect::<Vec<_>>().join(" ");
    code.contains(&format!(
        "#[expect( clippy::{LINT}, reason = )] {function}("
    ))
}

#[test]
fn moving_an_opt_out_within_its_crate_is_not_allowed() {
    let source = format!("#[expect( clippy::{LINT}, reason = \"test\" )] fn other() {{}}");
    assert_eq!(tokens(&source, LINT), 1);
    assert!(!owns_opt_out(&source, "fn open_for_write"));
}

/// Only the owning crates opt out, once each, and no crate carries its own
/// `clippy.toml` that would shadow the root one.
#[test]
fn only_the_funnel_functions_opt_out() {
    for (file, function) in [
        ("core/cache/src/lib.rs", "fn open_for_write"),
        ("core/proc/src/lib.rs", "pub fn command"),
        ("core/proc/src/memlog.rs", "fn reset_peak"),
    ] {
        let source = read(&PathBuf::from(ROOT).join(file));
        assert!(
            owns_opt_out(&source, function),
            "expected the opt-out on {file}: {function}"
        );
    }
    let mut counts: BTreeMap<String, usize> = BTreeMap::new();
    let all = members();
    for member in &all {
        assert!(
            !member.dir.join("clippy.toml").exists() && !member.dir.join(".clippy.toml").exists(),
            "{} has its own clippy.toml, which would replace the root funnels for that crate",
            member.name
        );
        let n: usize = rs_files_under(&member.dir)
            .iter()
            .map(|p| tokens(&read(p), LINT))
            .sum();
        if n > 0 {
            counts.insert(member.name.clone(), n);
        }
    }
    let want: BTreeMap<String, usize> = OPT_OUTS
        .iter()
        .map(|(n, c)| ((*n).to_string(), *c))
        .collect();
    assert_eq!(
        counts, want,
        "opt-outs of the clippy funnels differ from the one funnel function per owner"
    );
    assert!(
        tokens(&format!("#[expect(clippy::{LINT})]"), LINT) == 1,
        "control: the counter does not see the attribute"
    );
}
